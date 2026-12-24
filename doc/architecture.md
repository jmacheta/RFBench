# Architecture

RFBench controls RF measurement instruments (spectrum analyzers, SDRs, VNAs, generators) from a web UI and over the network.
It has two layers:

- **Layer 1, control.** Every device is reachable with all its functions, as if the user sat at it. A plugin per device
  family describes the device ([device model](device_model.md)); the server lets every client control and watch it.
- **Layer 2, measurement and presentation.** Plots, markers, trace processing, measurements and the web UI work on the data
  layer 1 delivers. Layer 2 is shared by all devices; it finds what it needs through semantic tags.

```
 web UI ──WebSocket──┐
                     ├── server: device manager · protocol · layer 2 (measure)
 other server ───────┘          │ (in-process C++ interface, one thread per device)
   (plugin remote)              ├── plugin tinysa  ── USB serial ── tinySA
                                ├── plugin fsh     ── TCP SCPI   ── R&S FSH
                                ├── plugin rsa     ── (in rfb-plugin-host) ── vendor lib ── Tektronix RSA
                                ├── plugin librevna ── USB (libusb) ── LibreVNA
                                ├── plugin librecal ── USB serial ── LibreCAL
                                ├── plugin soapy   ── SoapySDR   ── SDRs
                                ├── plugin remote  ── WebSocket  ── another RFBench server
                                ├── plugin file    ── IQ recordings (SigMF) on disk
                                └── plugin sim     (simulated devices, tests)
```

## Components

| Directory | Component | Depends on | Document |
| --- | --- | --- | --- |
| `sdk/transport` | byte streams: serial, TCP, SCPI, USB enumeration, child processes, session recording and replay | — | [plugin guide](plugin_guide.md#transport) |
| `sdk/device` | device model types, `Device`/`Driver` interfaces, `DeviceRunner`, plugin loader | `sdk/transport` (USB enumeration) | [device model](device_model.md) |
| `sdk/host` | a plugin module in a process of its own: `HostedDriver` and the program `rfb-plugin-host` | `sdk/device`, `sdk/transport` | [server internals](server.md#process-host) |
| `plugins/<name>` | one device family | `sdk/device`, `sdk/transport` | `doc/plugins/<name>.md` |
| `server` | device manager, protocol, layer 2 per client, `rfb` command line | `sdk/device`, `sdk/host`, `measure`, civetweb | [protocol](protocol.md), [server internals](server.md) |
| `webui` | browser application | the protocol only | [web UI](webui.md) |
| `measure` | layer 2: trace processing, markers, measurements; runs in the server | `sdk/device` | [measurement](measurement.md) |

Components meet only at the interfaces in these documents. A plugin never includes server code; the web UI never sees a
plugin. An agent working on one plugin reads the device model, the plugin guide and that plugin's document.

## Project layout

The repository is a monorepo of CMake projects: sdk/device, sdk/transport, server, every plugin and webui is a component
with its own `CMakeLists.txt`. A package one component uses is declared in that component's `CMakeLists.txt`; a package
several use (googletest, nlohmann_json, civetweb) once in `cmake/requirements.cmake`. Each component is a CMake project — a `project(...)`
in its own `CMakeLists.txt` — with the layout below; the sim plugin, `plugins/sim/`, is the example. The root
`CMakeLists.txt`, the presets and CI configure, build and test everything with the same commands.

Every C++ component has the same layout:

```
<component>/
  CMakeLists.txt
  src/                    sources, one file per concern
  src/include/<ns>/...    public headers: what other projects include
  src/include_private/    private headers: inline helpers, the using-declarations, internal types
  tests/                  unit and hardware tests; recordings in tests/data/
  cmake/                  only when the project needs its own helpers
```

`bench/` is the exception to the layout: the data path benchmark, its own replay device and no tests, built only on
request ([building and testing](development/building_and_testing.md#benchmark)).

webui keeps npm's own layout: its tests run through the npm scripts (Vitest in `src/lib/`, Playwright in `e2e/`) and
moving them into `tests/` would fight the npm and Playwright configuration for no gain.

## Layer 1: control

- A plugin is a shared library with a `Driver`. The server loads every plugin it finds, asks each to `discover` devices, and
  opens a device on request.
- Each open device has a `DeviceRunner`: one thread that makes every call into the plugin, a command queue, and an acquire
  loop that runs while a client watches the device.
- Long operations are normal. A sweep of minutes is a state ("busy until 12:04:31"), never an error. A device is reported
  unresponsive only when it stays silent well past the end the plugin announced.
- The core applies no limits of its own: whatever the device can be set to, a write attempts. The device protects itself.
  Rules of the test bench (levels on receiver inputs, outputs off after tests) live in the test code
  ([hardware bench](development/hardware_bench.md)).

## Data path

A frame is never changed once the plugin has delivered it, and it is passed on by shared ownership:

- The plugin fills the `Frame`'s own vectors and moves the frame into `Sink::frame`; the `DeviceRunner` moves it into a
  `std::shared_ptr<Frame const>`, so the owner reads the very memory the plugin filled and may keep it past the callback.
- The server encodes a frame once, into an immutable `std::shared_ptr<std::string const>` that every client's send queue
  holds; only a client with layer-2 settings gets an encoding of its own. The channel data is copied whole into it (the
  wire is little-endian float32, the layout of the supported hosts); JSON holds the header only.
- A slow client fills only its own send queue, which is bounded ([protocol](protocol.md#delivery)); the device thread
  never waits for a client.

## Layer 2: measurement

A function belongs to layer 2 exactly when it can be computed correctly from the frames layer 2 receives, at their rate and
resolution, given their provenance. Everything that shapes the data inside the device is a device parameter.

| Kind | Examples | Where |
| --- | --- | --- |
| Shapes the data | RBW, VBW, detector, averaging domain, points, sweep time, attenuation, reference level, VNA error correction, IFBW | device parameter; its value travels with every frame |
| Computed from data | markers, trace averaging and hold, memory traces and trace math, limit lines, channel power, OBW, VNA formats (log magnitude, phase, group delay, SWR, Smith), spectrum, waterfall, views over time and constellation from IQ | layer 2 |
| Device results | frequency counter, native ACP, phase noise marker | device action or read-only parameter, shown by layer 2 |

- Markers live in layer 2 and are not mirrored on the device. The device's own markers stay reachable in its panel.
- Trace averaging in layer 2 is done in power: the frame's level to linear power, the mean, back to the frame's unit
  (device_model.md, Units). Max/min hold in layer 2 checks the device sweep counter
  and marks a held trace incomplete when sweeps were missed; the user can switch the hold to the device instead. Layer 2 never
  holds or averages on top of a device hold or average unless asked, and then labels it.
- A measurement is a function from frames and its parameters to a result and warnings. It never changes device settings by
  itself; it may suggest settings that the user applies.

## Discovery and addresses

An address is `<plugin>:<locator>[?options]`, e.g. `tinysa:/dev/ttyACM1`, `fsh:192.168.11.117`, `sim:analyzer?seed=1`
([device model §1](device_model.md#1-identifiers-and-addresses)). Discovery runs on request, per plugin,
asynchronously with a time limit, and never touches a device that is open. Serial ports are opened only after their USB
identity matches the plugin, and always exclusively (`TIOCEXCL`).

## Control and watching

There is no owner: every client that reaches the server may write, run actions, record, calibrate and close an open
device. Writes are serialised, the last one wins, and every watcher receives the schema, values and frames. One operation
or calibration runs at a time (`busy`).

Settings changed on the device's own panel are seen when values are read: when watching starts, after every write, when a
plugin notices a change by itself, and on "Refresh" ([device model §4.3](device_model.md#43-changes-made-outside-rfbench)).

## Relay

The plugin [`remote`](plugins/remote.md) presents the devices of another RFBench server as local ones.

## Process host

A plugin whose vendor library may hang, crash or allow one connection per process (the Tektronix `rsa`) runs outside the
server, in `rfb-plugin-host`: one process per open device and one per discovery. The plugin's code is the same either way,
and clients see no difference ([server internals](server.md#process-host)).
