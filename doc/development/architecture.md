# Architecture

## Processes

```
 GUI (browser)   Python   rfb CLI   agent (MCP)
       └──────────┴─────────┴──────────┘
                    │ API: JSON-RPC + binary frames over WebSocket
           ┌────────┴─────────────────────────────┐
           │ rfb (engine)                         │
           │ instruments, sessions, measurements, │
           │ DSP pipeline, safety, recording      │
           │ built-in and loaded plugins          │
           └───┬──────────────────────┬───────────┘
               │ in process           │ driver protocol (local socket + shared memory, or TLS)
        drivers of plugins      rfb-relay: started by the engine on this machine,
                                or started by the user on any machine
```

- `rfbench_core` is a static library holding the model, the registry and the services; the engine and the relay link
  it. Plugins link nothing of it.
- The engine owns the instruments it uses ([sessions](../functional/instruments.md#sessions-and-sharing)); a relay
  leases an instrument to one engine at a time.
- The relay is a second executable built from the same core, in transport mode or in driver mode
  ([remote instruments](../functional/remote_instruments.md)).

## Source layout

| Folder | Contents |
| --- | --- |
| `core/` | `rfbench_core` (the model, the plugin registry, the services) and its public headers, `plugin.h` among them; the engine executable `rfb` in `core/rfb/`; the transport library in `core/transport/`; the API server in `core/server/` |
| `relay/` | the relay executable `rfb-relay` |
| `gui/` | the web GUI (TypeScript), bundled into static files that the engine serves |
| `plugins/` | drivers, one folder per plugin |
| `python/` | the Python client package |
| `schema/` | the OpenRPC schema and the code generator |
| `tests/` | unit tests; hardware tests in `tests/hardware/` |

## Plugins

The interface between the engine and a plugin is C: `core/include/rfbench/plugin.h` is all a plugin compiles against,
and a plugin can be written in C23 or C++26 and built with GCC 14 or newer. A module exports two functions:

- `rfbench_plugin_entry_v<N>`, whose name carries the plugin ABI version `RFBENCH_PLUGIN_ABI_VERSION`; it returns the
  plugin's description (`RfbenchPlugin`). A module built for another version exports another name, so the engine never
  calls into a module it does not match;
- `rfbench_plugin_abi_version`, under the same name in every version, so that the engine can say which version a
  refused module was built for.

Within a version, structures only grow at the end, and each carries `struct_size`: the caller sets it to the size it was
compiled with, and the callee uses only the fields both sizes cover, so that an older plugin and a newer engine (or the
reverse) work together. A change that cannot be made by appending raises the version. The entry point gets a host for
logging, so that a plugin that cannot work here (its vendor library is missing) returns no description and says why.
A driver that asks for isolation loads its vendor library in `open`, never when its module loads.

`RFBENCH_PLUGIN_DEFINE_ENTRY` defines both functions, and `rfbench_add_plugin` in `cmake/plugins.cmake` builds the same
sources twice:

- a **module** (`rfbench_plugin_<name>.so`, `.dll` on Windows) that the engine loads at run time
  ([plugin search](#plugin-search));
- a **built-in** plugin (`rfbench_plugin_<name>_builtin`, a static library) whose entry point is named after the
  plugin (`rfbench_plugin_entry_v1_<name>`). `rfbench_link_builtin_plugins(<program> <name>...)` links it into a
  program, with a generated source that records each entry point before `main`.

The engine calls an entry point only after the module's loader has returned, one at a time and outside the lock that
guards the plugin list, and checks the description (version, size, name, drivers); it refuses a module that is not loadable, exports another version, is no plugin,
returns a bad description or a name already taken, and keeps the reason in `plugin_errors()`. `shutdown_plugins()`,
called before `main` returns while every module is still loaded, calls each plugin's `shutdown`, the last added first.
No function of the interface throws or calls back into the registry.

A plugin contributes any of:

- **drivers**: each has a name, discovers the instruments it can reach and opens one, returning an instrument that
  lists the capability IDs it offers;
- **SCPI profiles**: data files installed next to the module, which the generic SCPI driver reads (the SoapySDR plugin
  reads its Soapy profiles from next to its own module, which it finds with `dladdr`; the built-in variant has none);
- **measurements**: host implementations registered by measurement ID, with the capability IDs they need.

What a plugin adds beyond the schema (device settings, its own measurements) describes itself: a descriptor gives each
setting's or parameter's name, type, unit, range or allowed values and help text. The API has generic calls that list
descriptors and get, set or run by name, and the Python client, the GUI and the agent tools build their objects from
the descriptors at run time.

## Capabilities in code

Each capability of the [instrument model](../functional/instruments.md) is a C structure of function pointers with a
versioned ID (`spectrum.v1`) in `core/include/rfbench/plugin.h`, written by hand until the code generator of step 12
produces it from the schema. A published capability keeps its meaning: a change in meaning makes a new version with a new ID, a driver may
offer several versions, and the engine adapts an older version to the newer one where it can, so a plugin built against
`spectrum.v1` keeps working when `spectrum.v2` appears. Within a version, a capability's function table and settings
grow only at their end, like every structure. C++ wrappers serve both sides: a driver author implements a C++
class and the header-only `driver.hpp` fills the C tables (exceptions become `RFBENCH_ERROR_INTERNAL`), and the engine
calls the capability through the C++ objects of `instrument.hpp` (`Instrument`, `Spectrum`, `Iq`, `DeviceSettings`). Settings go
through one call per capability that takes the requested settings, with a bit for each group to change, and returns
every setting as applied, so that drivers can apply coupled settings in the order the device needs. The header states
the rules for threads, memory and errors.

## Transport library

`rfbench_transport` (`core/transport/`) is a static library of byte streams that plugins link; the core does not use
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

A driver runs in the engine's process unless it needs isolation, and then the engine runs it in a local relay that it
starts, supervises and stops itself; the user never starts these relays. The engine isolates a driver when:

- its plugin asks for it, because its vendor library has symbols that clash with other libraries, or exists only for
  another architecture (a 32-bit library);
- its vendor library allows one device per process (the Linux RSA API 1.0.0014): each open instrument gets its own
  relay;
- the operator marks the driver isolated, or the driver crashed before: the engine restarts it isolated.

The discovery of an isolated driver runs in a local relay as well, since it may need the vendor library.

The local relay talks to the engine over a local socket for control and a shared-memory ring buffer for data, so that
isolation costs no bandwidth. When it crashes, the engine marks its instruments disconnected, restarts it with a
back-off and reapplies the last settings. A relay the user starts by hand, on this or another machine, is used in the
same way once the engine has paired with it.

## Threads and performance

A device takes one command at a time, so each instrument has one **control thread** that owns its commands; drivers
need no locking of their own for control. Everything else runs in parallel:

- each stream has an **acquisition thread** that reads into a ring of preallocated buffers and is never held up by
  computation; a driver declares whether its library allows reads while a control call runs (SoapySDR does, the RSA API
  does not), and the engine serializes the two only when it does not. The SoapySDR driver shares its stream itself: a
  read holds it for one `readStream` call of at most 10 ms, a control call that changes the stream takes it between two
  such calls, and the read waits meanwhile in steps of 1 ms that keep to its timeout and abort;
- the **DSP pipeline** (windowing, FFT, detectors, averaging, stitching, persistence, measurements) runs on a
  work-stealing thread pool, in parallel across blocks, segments and instruments, with SIMD FFTs; buffers are
  reference-counted and shared without copies between the pipeline, subscribers and recording;
- a **GPU backend** (Vulkan compute, [D9](../roadmap.md#open-decisions)) takes the heaviest stages when a GPU is
  present: persistence and spectrograms at full rate, FFTs with high overlap, many instruments at once. The CPU
  implementation is the reference, and tests compare the GPU results against it;
- when the pipeline falls behind, it drops display frames, never data being recorded, and reports what it dropped.

Control steps are bounded: waiting for data takes at most 10 ms at a time, a large transfer (a long trace over GPIB or
USB serial, a binary block from a slow instrument) is read in chunks with queued aborts and changes served between
them, a sweep's completion is polled (status byte, event register) or signalled (service request) instead of waited for
with `*OPC?`, and an abort travels on the protocol's out-of-band channel (the HiSLIP asynchronous channel, the VXI-11
abort channel, the USBTMC control endpoint); a raw socket or a serial port gets the instrument's abort command between
steps. A blocking driver call (connecting to an RSA, restarting its stream after a setting change, a SCPI reply that has
not started) keeps the control thread for its own duration; the instrument reports itself `busy` meanwhile (`sweeping` while it only sweeps), and queued
requests run afterwards. A driver restarts its acquisition itself when a setting needs it (every setting on the RSA, and on an
SDR through the SoapySDR driver, since a SoapySDR module does not say which samples follow a retune), drops the samples taken before the change, and marks each block with the generation of the
settings it was taken with. The throughput targets are in
[interfaces](../functional/interfaces.md#performance-targets).

`InstrumentControl` (`instrument_control.hpp`) is that control thread for `spectrum.v1`, `signal_source.v1` and
`device_settings.v1` today. It holds the instrument's maximum output level and checks every source configure against it on
the control thread, where nothing else can change the source between the check and the call: a level above it, or
switching the output on at a level above it, fails with the engine's own `safety_limit_status`, and a source that applies
a level above it with the output on gets its outputs switched off. `outputs_off` queues the driver's `outputs_off` as the
engine's own request after those queued before, so that a request of the leaving controller cannot switch an output on
after it. After every driver call it asks the instrument whether the driver reported a mode switch, and then reads the
identity and hands the capabilities usable now to the server, which ends the subscriptions of a capability that is no
longer usable. An instrument that has
`iq.v1` and no `spectrum.v1` gets the engine's `IqSpectrum` (`iq_spectrum.hpp`) from `Instrument`, a `spectrum.v1`
built with the tables of `driver.hpp`, so that `InstrumentControl`, the server and the GUI handle it as any other
spectrum. It retunes segment by segment and reads the samples in `acquire`, on the control thread, in reads no longer
than the segment needs, and computes each segment there with pocketfft (header-only, single-threaded, the frames of a
segment in one batched call). A retune, which restarts the SoapySDR driver's stream, takes 30 to 135 ms, far longer than the
computation of a segment, so no thread pool is used yet; the acquisition thread and the DSP pipeline above
take over once VBW needs them. The trace modes are applied by `InstrumentControl` to the traces of every `spectrum.v1`, on its control
thread, because the cost of a fold is far below that of a sweep. Its settings generation is its own: it grows with every change of its
settings and of the IQ settings by others, its own retunes keep it, and it drops blocks of another IQ generation than
the one it tuned. A device setting is a request like the others (`describe_settings`,
`get_setting`, `set_setting`); a change reads the spectrum settings back afterwards, so that the thread knows the new
settings generation and drops the traces of the old one, and `IqSpectrum` reads the IQ settings back at every configure,
so that a change of the stream by a device setting starts its own new generation. Requests from any thread
queue and run in order, and their results come back through callbacks, which an event loop posts to itself. While a
subscriber or a single acquire waits, the thread acquires in slices of 100 ms and serves the queue between them, so a
configure takes effect before the next trace; it drops a trace of another settings generation than the last applied
settings and acquires again. Each request carries its client, so a client can abort its own. A second thread repeats
the driver's abort every 10 ms until the aborted call returns. Closing refuses new requests, aborts the running call,
joins both threads, then closes the driver.

The API server (`rfbench_server`, Boost.Beast) has one event loop thread for its connections, sessions and instrument
registry. The control threads' callbacks post their results into it, and discovering, opening and closing instruments,
which may take seconds, run on one worker thread that keeps them in order, so the loop never waits for a device. The same port serves the GUI's files over HTTP from `<datadir>/rfbench/gui`, found
relative to the executable like the plugins; a path that resolves outside that directory gets 404. With a certificate,
every connection on the port is TLS (Beast's `ssl_stream` over OpenSSL, TLS 1.3, no session tickets), so a session holds
a plain or a TLS WebSocket and the code that reads and writes it visits either. `session.hello` reads the token store
at every call on the loop thread, so that `rfb token`, a separate process, takes effect at once.

## Driver protocol

A driver behind a relay is reached through the driver protocol of the
[remote instruments](../functional/remote_instruments.md#the-driver-protocol): a proxy driver in the engine implements
the capability structures by sending each call to the relay, which calls the real driver. Both sides use the types
generated from the schema ([D4](../roadmap.md#open-decisions)), so the proxy is generated too.

## Plugin search

The engine loads every `rfbench_plugin_*.so` (`.dll` on Windows) file in `<libdir>/rfbench/plugins` of its own
installation, found relative to its executable, then in the user's plugin directory (`$XDG_DATA_HOME/rfbench/plugins`, or `~/.local/share/rfbench/plugins`; other platforms
follow when they are supported), then any `--plugin-path` directory. On a name clash the built-in plugin
wins, then the installed one, then the user's, so that a user directory cannot replace a plugin of the installation. A
refused module stays listed with its reason. Other files there are plugins' own dependencies, found next to the module
that needs them and never in the current folder.

## Logging

The engine and every driver log through the core's logger, each message tagged with its instrument; the log goes to a
rotated file in the user's log directory. Clients subscribe to log messages through the API by level and instrument,
and the agent tools read the recent messages of an instrument.

## Targets

The engine, the relay and plugins are built for 64-bit targets; the plugin structures are laid out without padding there.

## Units and time

Frequencies are `double` Hz, levels are `double` in the unit their name says, timestamps are UTC nanoseconds with the
source of the time recorded.

## Platform code

Platform-specific code lives in `core/library.cpp` (loading modules) and, as it grows, in files named after the
platform service they wrap; no other file uses `#ifdef _WIN32`.
