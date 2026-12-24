# Server internals

The server (`server/`, executable `rfb`) loads plugins, runs one `DeviceRunner` per open device, and speaks
[the protocol](protocol.md) to clients. It depends on `sdk/device` and civetweb.

## Files at run time

| What | Build tree | Found by `rfb` at |
| --- | --- | --- |
| `rfb` | `build/<preset>/<Config>/rfb` | — |
| plugin modules `rfbench_plugin_<name>.so` (Windows: `.dll`) | `build/<preset>/<Config>/plugins/` | `<directory of rfb>/plugins/`, or every `--plugins <dir>` given |
| saved calibrations `<VNA serial>.json` | `$XDG_DATA_HOME/rfbench/calibration/` (`~/.local/share/...`; Windows: `%LOCALAPPDATA%\rfbench\calibration\`) | `calibration.load` without a file |
| level calibrations `<serial or address>/<name>.json`, `last` | `$XDG_DATA_HOME/rfbench/level_calibration/` (Windows: `%LOCALAPPDATA%\rfbench\level_calibration\`) | `calibration.level.*`; `last` is loaded when the device opens |
| calibration kits `kits.json` | `$XDG_DATA_HOME/rfbench/calibration_kits/` (Windows: `%LOCALAPPDATA%\rfbench\calibration_kits\`) | `calibration.kit.*` and `calibration.manual.start` |
| IQ recordings `<name>.sigmf-data`, `.sigmf-meta` | `$XDG_DATA_HOME/rfbench/recordings/` (Windows: `%LOCALAPPDATA%\rfbench\recordings\`) | `record.start` writes them, the [file plugin](plugins/file.md) plays them, `GET /recordings/<file>` downloads them |
| web UI files | `build/<preset>/<Config>/webui/` | `<directory of rfb>/webui/`, or `--webui <dir>` |

- `cmake/rfbench_plugin.cmake` (included by the root `CMakeLists.txt`) defines
  `rfbench_add_plugin(<name> SOURCES ... [OUTPUT_DIRECTORY <dir>])`: a `MODULE` library named `rfbench_plugin_<name>`,
  linked to `rfbench_device` and `rfbench_transport`, hidden visibility, output directory
  `${CMAKE_BINARY_DIR}/$<CONFIG>/plugins` unless `OUTPUT_DIRECTORY` is given (test modules use
  `${CMAKE_CURRENT_BINARY_DIR}` so that `rfb` never loads them). The root `CMakeLists.txt` sets `CMAKE_RUNTIME_OUTPUT_DIRECTORY` to
  `${CMAKE_BINARY_DIR}/$<CONFIG>`.
- Tests find modules through `$<TARGET_FILE:...>` passed as a compile definition or argument, never through a fixed path.
- A module that fails to load is logged with the reason and skipped; the others load.

## Command line

`rfb` parses its command line with p-ranav/argparse (CPM, `GITHUB_REPOSITORY p-ranav/argparse`, `GIT_TAG v3.2`, linked only
into `rfb`). `rfb --help`, `rfb serve --help` and `rfb devices --help` print what every option does and its default;
`rfb --version` prints the project version.

| Command | Does |
| --- | --- |
| `rfb devices [options]` | loads plugins, runs discovery once (5 s deadline), prints one line per device: address, label, serial, `in use` |
| `rfb serve [options]` | serves the protocol and the web UI |

| Option | Both | Default | Says |
| --- | --- | --- | --- |
| `--plugins <dir>` | yes | `plugins/` next to the executable | a directory of plugin modules; repeatable |
| `--address <a>` | yes | none | an address discovery cannot find, e.g. `fsh:192.168.11.117`; repeatable, and given to `DiscoveryContext::configured` |
| `--log-level <trace\|debug\|info\|warning\|error>` | yes | `info` | the lowest level the log keeps |
| `--log-file <path>` | yes | none | append the log to this file |
| `--port <n>` | serve | `8080` | the port to listen on |
| `--bind <ip>` | serve | `127.0.0.1` | the address to listen on |
| `--webui <dir>` | serve | `webui/` next to the executable | the directory of the web UI files |

Exit codes: 0 when the command ran, 1 when it failed (the discovery did not answer, civetweb could not listen), 2 for a
command line the usage does not cover — an unknown option, a value outside the choices, or no subcommand. argparse reports
those as an exception; `rfb` prints its message and the usage of the subcommand it names to stderr.

## Logging

spdlog (CPM, `GIT_TAG v1.15.3`, `SPDLOG_USE_STD_FORMAT ON`, `SPDLOG_BUILD_SHARED OFF`, linked into `rfbench_server` and
`rfb`) writes one logger per component: `server` for the server and one named after each plugin, fed by that plugin's
`Host::log`. Plugins do not link spdlog. A colour `stderr_color_sink_mt` always writes, and a `basic_file_sink_mt` joins
it when `--log-file` names a file; the pattern is `%H:%M:%S.%e %^%-7l%$ [%n] %v`; warn-and-above lines flush as they
are written, the rest flush every second. The device
model's `Level` maps 1:1 (`warning` is spdlog's `warn`), and `Host::log_level()` gives a plugin the level the log keeps.

| Level | Shows |
| --- | --- |
| `info` | start (the bind address and port, the web UI directory, the plugins loaded); a client connecting and leaving (client id, peer address); a device opened and closed (id, address, label, and the reason when an error closed it); control taken and released; unresponsive and responsive; every error response with its method and code; the frame statistics |
| `debug` | every request (client, method, id) and its outcome with the time it took; each write's changes and the outcome of every entry |
| `trace` | the traffic to and from a device, one line per exchange |

**Frame statistics.** Every 10 s, one line per open device that has watchers, at `info`:

```
tinysa_55030 tinysa:/dev/ttyACM1: 1.5 frames/s, interval mean 670 ms max 690 ms, acquire mean 655 ms
```

The rate counts the frames of the window since the first watcher; the interval is the time between two frames; the acquire
time is the runner's time in `acquire` until the frame, taken from the start of the call or from the previous frame within
the same call. A device whose window holds no frame gets no line, and one without watchers none at all.

**Trace format.** `transport::traced` (doc/plugin_guide.md#transport) reports each write as `> <text>` and each successful
read as `< <text> (+<ms> ms)`, the milliseconds since the previous write. Printables are text with CR and LF as `\r` and
`\n`; anything else is `<N bytes: 0a 1b ...>` with its first 16 bytes; a line longer than 200 characters is cut with `…`.
A call that failed reports nothing. The tinySA and FSH wrap their stream with it when `Host::log_level()` is `trace`,
outside any recording, so recorded bytes stay the ones the device sent.

**Locks.** A log line is written outside the device manager's mutex: an answer queued under it carries its line, which the
caller writes after it released the mutex. No frame is logged at `info` or `debug`.

## civetweb

`cmake/requirements.cmake` adds civetweb v1.16 with CPM (`GITHUB_REPOSITORY civetweb/civetweb`, `GIT_TAG v1.16`) and the
options `CIVETWEB_ENABLE_WEBSOCKETS ON`, `CIVETWEB_ENABLE_SSL OFF`, `CIVETWEB_BUILD_TESTING OFF`,
`CIVETWEB_ENABLE_SERVER_EXECUTABLE OFF`, `CIVETWEB_ENABLE_ASAN OFF`, `BUILD_SHARED_LIBS OFF`, and the server links the
target `civetweb-c-library`. The server uses the C API (`civetweb.h`) only. The option and target names match
civetweb's CMake files.

`HttpServer::start` passes `listening_ports`, `num_threads` 8, `document_root`, `enable_directory_listing` no and
`tcp_nodelay` 1 to civetweb. With Nagle on (civetweb's default) a small message waits for the peer's delayed ACK — about
40 ms measured on this bench — which would put every command behind the frames of a fast stream on the wire; a command
reply never waits behind frames.

civetweb v1.16 needs
`CMAKE_POLICY_VERSION_MINIMUM 3.5` under CMake 4 or newer, which `cmake/requirements.cmake` sets around its
`CPMAddPackage` only. The tsan preset suppresses the two civetweb stop-flag races (`race:mg_close_connection`, `race:mg_stop`), the master thread's socket close at stop (`race:close_all_listening_sockets`) and the plutosdr module's mDNS scan (`deadlock:libdbus-1.so`) through
`cmake/tsan-suppressions.txt`.

## Layout

`server/` builds the static library `rfbench_server` — public headers under `server/src/include/rfbench/server/`
(`device_manager.hpp` for the core API, `http_server.hpp` for the HTTP and WebSocket layer, `logging.hpp` for the log), the sources split by concern under `server/src/` with the shared internals in `server/src/include_private/server_internal.hpp`, the IQ recordings in `server/src/record.cpp` (requests and events) and `server/src/recorder.cpp` (the writer), the layer-2 requests and the processed frames in `server/src/measure_requests.cpp` (their settings, files, frame header and memory slots in the other `measure_*.cpp`) over the library `rfbench_measure` (`measure/`, doc/measurement.md) — and the executable `rfb` (`server/src/main.cpp`). `HttpServer`:

```cpp
class HttpServer {        // civetweb in-process: /ws on the DeviceManager, static files from webui
public:
  static device::Result<HttpServer> start(DeviceManager &manager, std::string const &bind, std::uint16_t port,
                                          std::filesystem::path const &webui);   // Error{io_error} when it cannot listen
  ~HttpServer();          // stops civetweb, joins the sender threads; movable, not copyable
  std::uint16_t port() const;   // the bound port; port 0 in start picks a free one
};
```

`DeviceManager::disconnect` closes the client's queue; the sender thread belongs to `HttpServer`, which joins it in its
close handler.

## Core API

The core is independent of civetweb: the tests exercise it with in-memory clients, and `HttpServer` connects it to WebSockets.

```cpp
namespace rfbench::server {
using ClientId = std::string;                       // "c1", "c2", ... (returned by hello)

using EncodedFrame = std::shared_ptr<std::string const>;   // device::encode_frame output, immutable, shared by all clients
using Outgoing = std::variant<nlohmann::json, EncodedFrame>;

class SendQueue {                                   // one per client; thread safe
public:
  void push_text(nlohmann::json message);           // merges device.values as in "Send queue per client"
  void push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame);
  void set_streams(std::string const &device, std::map<device::Id, std::string> const &modes, bool only_new = false);   // "latest", "all", "none"; only_new keeps the streams that have a mode
  bool wants(std::string const &device, device::Id const &stream) const;   // true when the client receives that stream
  std::optional<Outgoing> pop(std::chrono::milliseconds timeout);  // text first in order, then frames; nullopt on timeout or close
  void close();
};

class DeviceManager {
public:
  DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured,
                device::WatchdogTiming watchdog = {});   // runners get a SteadyClock and these watchdog spans
  ~DeviceManager();                                 // closes every device
  std::vector<std::string> plugins() const;
  ClientId connect();
  std::shared_ptr<SendQueue> queue(ClientId const &client);
  void request(ClientId const &client, nlohmann::json const &message);   // one text message of the protocol; never blocks
  void disconnect(ClientId const &client);
};
}
```

Text messages stay `nlohmann::json` in the queue until the sender dumps them. The WebSocket handler calls `connect` on
open, `request` per text message, `disconnect` on close, and runs the client's sender thread over `queue(client)->pop`.
A client's message that comes in several WebSocket frames (a browser splits a large one, such as a calibration file) is
put together before it is parsed; one above 32 MiB closes the connection.

## Process host

A plugin runs in the server or in `rfb-plugin-host` (`sdk/host`), a program next to `rfb`. It runs in the host when an
empty file `rfbench_plugin_<name>.host` lies beside its module (`rsa`; `rfbench_add_plugin(... HOSTED)` writes it).
`--plugin-host <name>=on|off` overrides the file for debugging. The server never loads a hosted module.

The server sees a `HostedDriver`: each `discover` and each `open` starts a host, and the `Device` it returns makes every
call of the model in that process while the `DeviceRunner`, its watchdog and layer 2 stay in the server.

- **Channel.** A socket pair on Linux, a one-instance named pipe on Windows, reachable by the server and its host only.
  Messages are `[uint32 length][kind][payload]`: JSON, or a frame as the protocol's binary message. Both sides bound the
  size (64 MiB) and the nesting and give up on anything malformed; the server then stops the host.
- **A host that ends** gives `disconnected`, "the <name> plugin host ended unexpectedly"; a watched device closes, and
  opens again in a new host.
- **A host that hangs** is reported `unresponsive` by the watchdog as any device. Closing the device, or shutting down,
  asks the running call to stop and stops the host 3 s later (SIGTERM, then SIGKILL); a close that does not end is stopped
  after 3 s, a discovery 0.5 s after its deadline. A hung `open` ends only with the server, and like any hung open it
  holds up the other opens of its plugin until then.
- **Sessions that take time to end.** After a `Device` is destroyed, and after a failed `open`, the host says so and waits
  for `Driver::wait_until_released`, up to 30 s, before it answers or ends; the server then waits up to 35 s. A close of
  such a device takes that long: it holds one worker of the pool, the other devices stay usable, the closing device is
  no longer listed, and an open of it waits for the close. A host that hangs before this is stopped as above.
- **Stop during `acquire`.** The host returns with the result the stop reason its plugin saw last; when that was `pause` and
  the server's stop is `idle` by then, the server makes the call once more, so that the plugin sees `idle`.
- **Windows paths.** `rfb` and `rfb-plugin-host` run with the UTF-8 code page (their manifest, Windows 10 1903 or later), so
  module paths and data directories cross the channel in UTF-8 whatever characters they have.
- **The server ends** (also killed): on Linux the hosts get SIGKILL (the parent-death signal), on Windows their job
  object ends them. No host outlives it.

## Threads

| Thread | Owner | Does |
| --- | --- | --- |
| civetweb workers (`num_threads` 8) | civetweb | parse a request, check it, enqueue it; never call a `DeviceRunner` method that waits |
| worker pool (4 threads) | server | `devices.discover` (5 s deadline), `device.open` (`Driver::open` may take minutes), `device.close` |
| one per device | `DeviceRunner` | every call into the plugin; `RunnerEvents` callbacks |
| one per device | `DeviceRunner` watchdog | unresponsive check |
| one per client | server | sends that client's messages |
| one per calibration or manual step | server | switches the module, sweeps the VNA, restores both (`server/src/calibration_sequence.cpp`) |
| one per level calibration | server | drives the generator and the receiver, restores both (`server/src/level_sequence.cpp`) |
| one per recording | server | writes the IQ frames and the metadata (`server/src/recorder.cpp`) |
| one per computation on IQ | server | the spectrum or the views over time of one `iq` stream with one set of settings, then layer 2 of its clients (`server/src/iq_streams.cpp`) |

- **Request handling.** A civetweb data handler decodes the JSON and calls the device manager. `read`, `write`, `run` and
  `cancel` go to `DeviceRunner` methods, which only enqueue; their `done` callback builds the response and puts it in the
  client's send queue. For `device.run` the manager assigns `oN`, calls `DeviceRunner::run` and records (`oN`, client,
  `OperationId`) under the manager mutex; `progress` and `done` look the operation up under the same mutex.
- **Host.** One per open attempt, created before `Driver::open` with the device id the manager assigns at that moment.
  `log` is thread safe: it takes the manager mutex and queues `device.log` (levels `debug` and above; `trace` stays in the server log) to that device's watchers; during `open` it goes to
  the client that asked to open. `data_directory()` creates `$XDG_DATA_HOME/rfbench/<plugin>` on first call.
- **Delivery modes.** `latest`, `all` and `none` are kept per client and stream by the client's `SendQueue`
  (doc/protocol.md#delivery).
- **Discovery.** `devices.discover` runs one task per driver on the pool with one shared 5 s deadline; the answer is sorted by plugin (the address up to `:`), then label, then address, not in the order the tasks finished, and `devices.list` is sorted the same way.
- **Device manager.** Clients are held by `std::shared_ptr`; a `done` callback captures a `std::weak_ptr` and drops the
  response when the client is gone. One mutex guards the table of open devices, the control holders, the watcher sets and the per-device
  cache (last schema, merged values, last settings sequence, the last `busy` and `unresponsive` state). The enqueue methods of `DeviceRunner` (`read`, `write`, `run`, `cancel`, `watch`, `unwatch`) are called while holding it,
  after the entry was found in the table; `close()` and plugin calls never are.
- **Events.** `RunnerEvents` callbacks update the cache, encode the event once and add it to the send queue of every watcher.
  A frame is encoded once in the `frame` event, only when at least one client receives that stream (`latest` or `all`), and
  the bytes are shared by all clients. Steady-clock times (`busy` until) are converted to UTC when encoded; `time_point::max()` is encoded as `until: null`.
  The `device.run` response is queued before the manager mutex is released, and the `device.watch` response before the
  cached schema and values.
- **Calibration.** `calibration.detect` and `calibration.run` start a thread that calls the two runners and waits for
  each result, so that the sequence reads top to bottom; a cancel or a lost device ends every wait. Both entries point to
  the run, which makes writes, actions, release and close answer `busy`, and the VNA is watched for its duration. The
  `frame` event hands the raw frame to a running calibration and replaces it with the corrected one when the VNA has an
  active calibration, ahead of layer 2; a sweep counts for a standard when it started after the module confirmed the
  switch and the VNA answered a read: its arrival minus its own length (`time` - `time_start`, one machine's clock) is not
  before that answer. Shutdown cancels and joins these threads before the runners close.
  A step of a manual calibration runs on the same thread without a module. The manual calibration itself is data of the
  `DeviceEntry` (`server/src/calibration_manual.cpp`), checked against its held settings wherever the value cache changes;
  no connection owns it. The requests and the correction are in `calibration.cpp`, the file format in
  `calibration_file.cpp`, the kits file in `calibration_kits.cpp`.
- **Level calibration.** A run uses the run record of the VNA calibration (both devices `busy`, cancel, disconnect, lost
  device); the `frame` event queues the receiver's raw IQ blocks for it. The requests and the correction of dBFS frames
  (in the `frame` event and on computed frames, ahead of layer 2) are in `level_calibration.cpp`, the files in
  `level_file.cpp`.
- **Layer 2.** Each `DeviceEntry` holds a `measure::Processor` per (client, stream) that has settings — the processor
  keeps the state of every layer-2 trace 1–6 of the stream (doc/measurement.md#traces) — under the
  manager mutex. `measure.set` and `measure.reset` change it under that mutex; `device.unwatch` and disconnect drop the
  client's processors. The `frame` event runs the processors of the watchers that receive the stream, on the runner
  thread under the mutex, and pushes each such client its own encoded frame; the device's frame is encoded once, only
  when a watcher without a processor (or a frame layer 2 does not use) needs it. Each `DeviceEntry` also holds a
  `measure::Memory` per (client, stream) — the client's memory slots MEM1–MEM4, each with the frame it holds, its
  layer-2 trace mode, the trace number it was stored from and its provenance, and the last frame layer 2 processed for it on that stream — created by the
  frame fan-out when it first delivers a frame of that stream to the client, or by the first `measure.load` for that
  (client, stream), whichever comes first, kept independently of the processor's settings and dropped with them on
  unwatch or disconnect (doc/measurement.md#memory-traces). The entry also keeps the device's last frame per stream,
  the raw one, which the `measure.load` check reads the channel units and complex flags from.
- **Computed streams.** `on_schema` adds the `S.spectrum`, `S.time`, `S.constellation`, `S.demod` and `S.audio` streams and keeps two further
  schemas: the one the computing threads read IQ frames with, and the one layer 2 reads their results with (it tags the
  RBW, ENBW ratio and detector). The frame fan-out, on the runner thread, only queues the shared IQ frame for each
  (stream, settings) some watcher wants, starting and ending threads as needed; the views and the demodulation with equal
  settings share one. The queue holds at most 4 Mi samples; past that the waiting blocks are dropped and the next frame
  has `gap`, so a slow computation never delays the device or other clients. A thread computes without a lock and takes
  the manager mutex to deliver. Threads are joined outside the mutex: the unused ones after the fan-out released it, the
  rest once the device's runner is closed.
- **Recording.** A recording watches its device (`DeviceRunner::watch`), so it acquires with no client watching. The
  frame fan-out, on the runner thread, queues the shared IQ frame for the recording's writer thread before anything a
  client asked for. The queue holds at most 128 MiB of samples; past that a frame is dropped and the next one written
  starts a segment with a gap, so a slow disk never delays the device. The writer replaces the metadata file through a
  temporary one, every 500 ms while something changed. It reports to the manager under the mutex; the manager never
  joins it while holding the mutex. The file plugin reads the same directory, so a finished recording is a device of
  the next discovery.
- **Send queue per client.** A text queue (never dropped) and, per (device, stream) with waiting frames, a frame queue:
  `latest` holds one frame, which a newer one replaces; `all` holds up to `SendQueue::all_max_frames` (1024) frames and
  `all_max_bytes` (64 MiB) and drops the oldest. `pop` takes one frame of the stream at the front and moves the stream to
  the back. A push never waits, so a client that reads slowly costs the device thread nothing. A new `device.values` is merged per id into the queued
  one only when that is the last queued text message of the same device. The sender thread waits on a condition variable, sends text messages first in order, then the frames,
  with `mg_websocket_write`. A `device.values` caused by a write is queued before the write's response because the runner
  emits it before calling `done`.
- **Open.** Before calling `Driver::open` the manager returns the id of the open device when the address is open, or when
  its plugin and serial match an open device (one device reachable at two addresses); an empty serial never matches. The
  serial of an address is the one discovery gave, remembered for the run across rounds; an address no round has listed
  is first asked of its plugin's own `discover` (with the address among the configured ones), on the worker pool, and the
  open goes on with what that gave, so the id does not depend on a discovery round having run. An address being opened
  counts as open: a second request for it is recorded in the entry and answered with that
  open's result. An open of an address (or of a device with the serial) whose entry is still closing waits until its
  runner has closed and `device.closed` is out, then runs again. The
  manager inserts the table entry before constructing the runner. `device.open` answers after the runner's first `schema`
  event has filled the cache; if the runner emits `closed(error)` first, `device.open` answers with that error and the entry
  is removed. The manager holds one mutex per driver around `Driver::open`. The entry is inserted when the open starts, without a
  runner; until its first `schema` event every request other than a second open of the same address treats it as absent
  (`no_such_device`), `devices.list` leaves it out, and shutdown waits for the open through the worker pool.
- **Closed.** The table holds each `DeviceRunner` by `std::shared_ptr`. `closed(error)` (the device closed itself) sends
  `device.closed` with the error to the watchers, then posts a task to the worker pool that removes the entry, calls `close()` and drops the pointer. `closed(nullopt)` only sends
  `device.closed` to the watchers. `device.close` marks the entry closing and answers the closer at once; the entry keeps its
  id and address in the table until a worker has called `close()` (which sends `device.closed`), then leaves it and runs the
  opens that waited. The `closed(error)` task and shutdown take the entry out under the mutex and call `close()` without
  holding it; an id held by an entry that closed itself is free for a reopen at once. The
  entry is a `std::shared_ptr<DeviceEntry>` holding the runner, its `RunnerEvents` implementation, the watcher set and the
  cache; the `RunnerEvents` object refers to its entry by plain reference. A close path keeps its `shared_ptr` until
  `close()` has returned, so `closed(nullopt)` still reaches the watchers. The runner thread never destroys its own runner.
- **Reads.** The `done` of a `device.read` that reached the device also updates the cache; values that differ from it are
  sent to every watcher as `device.values` with the cached settings sequence.
- **Watch.** A second `device.watch` from the same client only changes its stream choices; it does not call
  `DeviceRunner::watch` again. `device.watch` adds the client to the watcher set and queues, under the same lock, the cached `device.schema`
  a `device.values` with all cached values, and `device.busy` and `device.unresponsive` when the device is busy or
  unresponsive.
- **Disconnect.** The client is removed from all watcher sets (calling `unwatch` for each), its control is released
  (`device.control` event to watchers), its sender thread is stopped and joined.
- **Shutdown** (SIGINT, SIGTERM): stop accepting, stop civetweb; `~DeviceManager` stops the worker pool first, then closes
  and drops every runner. Once shutdown starts, the `Progress` given to a running `Driver::open` returns `close`.

## Tests

- `DeviceManager` with the sim module (plugin directory `$<TARGET_FILE_DIR:rfbench_plugin_sim>`)
  on real time: tests open `sim:analyzer?speed=1000` so that sweeps take milliseconds (except
  `AWatchDuringALongSweepGetsTheBusyState`, which opens `sim:analyzer?speed=1`, writes `sweep_time` 600 and expects
  `device.busy` about 600 s ahead, and `CancelEndsARunningOperationAsCancelled`, which uses `speed=1` for a 5 s self test), call `connect` and `request`, and wait
  for messages with `queue(client)->pop` and a 5 s limit. Other modules in that directory may
  discover real devices on the bench, so tests assert only on `sim:` entries.
- The server in-process on port 0 (civetweb picks a free port, read back with `mg_get_server_ports`), clients with
  civetweb's client API (`mg_connect_websocket_client`).
- `measure.set` gives the client processed frames with its readouts (the sim's tone found at 100 MHz, −40 dBm) and
  `measure.reset` restarts them; settings that break a rule are `bad_request`; three clients keep their own settings, a
  client without settings gets the device's frames, and an unwatch drops a client's settings. `measure/tests/` tests the
  library on synthetic frames.
- `measure.store`, `measure.clear`, `measure.save` and `measure.load` over the manager with the sim module: the
  fan-out records the frame layer 2 processed for the client on that stream (before the trace math) in the client's
  memory, the store answers with the slot's file, the save →
  load round trip is byte-exact, and a malformed or mismatched file is refused with `bad_request`; the trace math
  replaces the processed frame's channels and the `measure` header carries `memory_math`. The hardware test
  `ALibreVnaThruDividedByItsStoredMemoryReadsZero` (label `hardware_rf`, setup `librevna_thru`,
  `server/tests/hw_measure.cpp` over a `DeviceManager` with the librevna module) divides the LibreVNA's S21 of the thru
  by its stored memory and expects the medians within 1 dB / 15° of 0 dB / 0° — the two sweeps differ by the receiver
  noise at the test's IF bandwidth.
- The command line through the `rfb` binary as a child process (`rfb devices`, and `rfb serve` with `--log-file` or on
  a port the test holds for the exit code 1), the statistics with `logging::start` over a log file and a sim device watched
  for 11 s (label `slow`), and `traced` on a scripted stream.
- The device id rule (doc/protocol.md) and the events the sim cannot raise — `device.opening`, `device.log`,
  `device.unresponsive`, `device.progress`, `operation.done` with a non-cancel error and the `device.read`/`device.write`
  device errors — through the `evtest` module: built for the tests only (`server/tests/evtest_plugin.cpp`, output to the
  server's build directory, so `rfb` never loads it), its `EvTest` suite runs a `DeviceManager` over that module alone,
  whose discovery lists the id-rule devices, with the watchdog spans lowered to 200 ms so that a call past its expected
  end reports after about 400 ms of real time.
