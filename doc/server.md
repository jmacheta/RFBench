# Server internals

The server (`server/`, executable `rfb`) loads plugins, runs one `DeviceRunner` per open device, and speaks
[the protocol](protocol.md) to clients. It depends on `sdk/device`,
`sdk/transport`, `sdk/host`, `measure` and civetweb.

## Files at run time

| What | Build tree | Found by `rfb` at |
| --- | --- | --- |
| `rfb` | `build/<preset>/<Config>/rfb` | — |
| plugin modules `rfbench_plugin_<name>.so` (Windows: `.dll`) | `build/<preset>/<Config>/plugins/` | `<directory of rfb>/plugins/`, or every `--plugins <dir>` given |
| saved calibrations `<VNA serial>.json` | `$XDG_DATA_HOME/rfbench/calibration/` (`~/.local/share/...`; Windows: `%LOCALAPPDATA%\rfbench\calibration\`) | `calibration.load` without a file |
| level calibrations `<serial or address>/<name>.json`, `last` | `$XDG_DATA_HOME/rfbench/level_calibration/` (Windows: `%LOCALAPPDATA%\rfbench\level_calibration\`) | `calibration.level.*`; `last` is loaded when the device opens |
| calibration kits `kits.json` | `$XDG_DATA_HOME/rfbench/calibration_kits/` (Windows: `%LOCALAPPDATA%\rfbench\calibration_kits\`) | `calibration.kit.*` and `calibration.manual.start` |
| IQ recordings `<name>.sigmf-data`, `.sigmf-meta` | `$XDG_DATA_HOME/rfbench/recordings/` (Windows: `%LOCALAPPDATA%\rfbench\recordings\`) | `record.start` writes them, the [file plugin](plugins/file.md) plays them, `GET /recordings/<file>` downloads them |
| [profiles of the standards](measurement.md#profiles-of-the-standards) `*.json` | `build/<preset>/<Config>/profiles/`, from `server/profiles/` | `<directory of rfb>/profiles/`; `run.profiles` |
| web UI files | `build/<preset>/<Config>/webui/` | `<directory of rfb>/webui/`, or `--webui <dir>` |

- `rfbench_add_plugin(<name> SOURCES ... [OUTPUT_DIRECTORY <dir>])` (`cmake/rfbench_plugin.cmake`) makes a `MODULE`
  library linked to `rfbench_device` and `rfbench_transport`, hidden visibility, output
  `${CMAKE_BINARY_DIR}/$<CONFIG>/plugins`. Test modules set `OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}` so that `rfb`
  never loads them.
- Tests find modules through `$<TARGET_FILE:...>` passed as a definition or argument, never a fixed path.
- A module that fails to load is logged with the reason and skipped.

## Command line

`rfb --help`, `rfb serve --help` and `rfb devices --help` describe every option; `rfb --version` prints the version.

| Command | Does |
| --- | --- |
| `rfb devices [options]` | loads plugins, runs discovery once (5 s), prints a line per device: address, label, serial, `in use` |
| `rfb serve [options]` | serves the protocol and the web UI |
| `rfb` | `rfb serve --open`: what a double click does |

| Option | Command | Default | Says |
| --- | --- | --- | --- |
| `--plugins <dir>` | both | `plugins/` next to the executable | a directory of plugin modules; repeatable |
| `--plugin-host <name>=on\|off` | both | the `.host` file ([Process host](#process-host)) | run a plugin in its own process or not |
| `--address <a>` | both | none | an address discovery cannot find (`fsh:192.168.11.117`); repeatable, in `DiscoveryContext::configured` |
| `--log-level <trace\|debug\|info\|warning\|error>` | both | `info` | the lowest level the log keeps |
| `--log-file <path>` | both | none | append the log to this file |
| `--port <n>` | serve | `8080` | port |
| `--bind <ip>` | serve | `127.0.0.1` | address to listen on |
| `--no-announce` | serve | off | do not answer [discovery queries](#discovery-of-servers) |
| `--open` | serve | off | open the web UI in the browser |
| `--webui <dir>` | serve | `webui/` next to the executable | web UI files |

Exit codes: 0 ran, 1 failed (discovery did not answer, cannot listen), 2 a command line the usage does not cover (the
message and the subcommand's usage go to stderr).

## Discovery of servers

**There is no TLS and no authentication: whoever reaches the port of a server that listens on the network controls its
devices.** By default it listens on `127.0.0.1` only, opens no UDP socket and is announced to nobody.

With `--bind` on a non-loopback IPv4 address (and without `--no-announce`) the server answers the query that the
[remote plugin](plugins/remote.md) of another `rfb` sends to the multicast group `239.255.82.70` and to broadcast, UDP
port 48650 (`rfbench/transport/announce.hpp`): a random id of the process, the HTTP port and the host name. Several
servers on one machine share the port and each answers a multicast or broadcast query. A server bound to one address
answers only queries from that address's subnet; interfaces that come up later hear broadcast, not multicast. IPv4
only. Windows asks on the first run whether `rfb` may listen: allow it on private networks (inbound TCP on the port and
UDP 48650).

`rfb` puts its id in `RFBENCH_INSTANCE`, so that it does not find itself, and `RFBENCH_DISCOVERY` says where discovery
goes: `lan` (set by `rfb` when unset), `off` (no queries, no answers) or `127.0.0.1:<port>`, a loopback port in place
of the network, for tests; a loopback server answers there too.

## Logging

spdlog, one logger per component: `server`, and one per plugin fed by its `Host::log` (plugins do not link spdlog).
Always to stderr, also to `--log-file`; pattern `%H:%M:%S.%e %^%-7l%$ [%n] %v`; warnings and above flush at once, the
rest every second. `Level` maps 1:1 (`warning` is `warn`).

| Level | Shows |
| --- | --- |
| `info` | start (bind address, port, web UI directory, plugins); clients connecting and leaving; devices opened and closed (with the error that closed one); unresponsive and responsive; every error response; frame statistics |
| `debug` | every request and its outcome with the time taken; each write's changes and every entry's outcome |
| `trace` | device traffic, one line per exchange |

**Frame statistics.** Every 10 s, at `info`, one line per watched device whose window holds a frame:

```
tinysa_55030 tinysa:/dev/ttyACM1: 1.5 frames/s, interval mean 670 ms max 690 ms, acquire mean 655 ms
```

The rate is over the window since the first watcher; the acquire time is the runner's time in `acquire` until the frame.

**Trace format.** `transport::traced` ([plugin guide](plugin_guide.md#transport)) logs `> <text>` per write and
`< <text> (+<ms> ms)` per successful read (ms since the last write). CR and LF print as `\r`, `\n`; binary as
`<N bytes: 0a 1b ...>` (first 16 bytes); lines are cut at 200 characters; a failed call logs nothing. The tinySA and FSH
wrap their stream when `log_level()` is `trace`, outside any recording, so recorded bytes stay the device's.

**Locks.** A log line is written outside the device manager's mutex (a line queued under it is written after release).
No frame is logged at `info` or `debug`.

## civetweb

Added by CPM in `cmake/requirements.cmake` (WebSockets on, SSL off, static); the server uses the C API only.

- `HttpServer::start` sets 8 threads, no directory listing and `tcp_nodelay`: with Nagle a small reply waits for the
  peer's delayed ACK, behind the frames on the wire. `websocket_timeout_ms` (ping, 5 s, ping/pong on) finds a silent
  client; `request_timeout_ms` (send limit, 10 s) ends a send that makes no progress.
- civetweb 1.16 needs `CMAKE_POLICY_VERSION_MINIMUM 3.5` under CMake 4, set around its `CPMAddPackage` only.
- `cmake/tsan-suppressions.txt` (tsan preset) suppresses its stop-flag races, the master socket close at stop, and the
  plutosdr module's mDNS scan.

## Layout

`server/` builds the static library `rfbench_server` (public headers in `server/src/include/rfbench/server/`, shared
internals in `server/src/include_private/server_internal.hpp`) over `rfbench_measure` ([measurement](measurement.md)),
and the executable `rfb` (`server/src/main.cpp`). Sources in `server/src/`:

| Files | Concern |
| --- | --- |
| `announcer.cpp` | the answers to discovery queries |
| `device_manager.cpp`, `open_close.cpp`, `watch.cpp`, `write_action.cpp`, `discovery.cpp` | the core API and requests |
| `http_server.cpp`, `send_queue.cpp` | HTTP, WebSocket, per-client queue |
| `measure_*.cpp` | layer-2 requests, settings, files, frame header, memories |
| `calibration*.cpp`, `level_*.cpp`, `response_sequence.cpp` | VNA and level calibration, response of a device under test |
| `tone_calls.cpp` | what level calibration and response share: a generator and a receiver |
| `run_*.cpp` | measurement runs: requests, order of the sweeps |
| `autoset.cpp`, `preset.cpp` | Auto set and Preset |
| `record.cpp`, `recorder.cpp` | IQ recording requests and writer |
| `iq_streams.cpp` | computed streams |
| `logging.cpp`, `request_log.cpp` | log |

```cpp
class HttpServer {        // civetweb in-process: /ws on the DeviceManager, static files from webui
public:
  static device::Result<HttpServer> start(DeviceManager &manager, std::string const &bind, std::uint16_t port,
      std::filesystem::path const &webui, std::chrono::milliseconds ping = 5s,
      std::chrono::milliseconds send_limit = 10s);   // Error{io_error} when it cannot listen
  ~HttpServer();          // stops civetweb, joins the sender threads; movable, not copyable
  std::uint16_t port() const;   // the bound port; port 0 in start picks a free one
};
```

`DeviceManager::disconnect` closes the client's queue; the sender thread belongs to `HttpServer`, which joins it in its
close handler.

## Core API

The core is independent of civetweb: the tests exercise it with in-memory clients, and `HttpServer` connects it to
WebSockets.

```cpp
namespace rfbench::server {
using ClientId = std::string;                       // "c1", "c2", ... (returned by hello)

using EncodedFrame = std::shared_ptr<std::string const>;   // device::encode_frame output, immutable, shared by all clients
using Outgoing = std::variant<nlohmann::json, EncodedFrame>;

class SendQueue {                                   // one per client; thread safe
public:
  void push_text(nlohmann::json message);           // merges device.values, see "Send queue"
  void push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame);
  void set_streams(std::string const &device, std::map<device::Id, std::string> const &modes, bool only_new = false);   // "latest", "all", "none"; only_new keeps the streams that have a mode
  bool wants(std::string const &device, device::Id const &stream) const;   // true when the client receives that stream
  std::optional<Outgoing> pop(std::chrono::milliseconds timeout);  // text first in order, then frames; nullopt on timeout or close
  void close();
};

class DeviceManager {
public:
  DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured,
                device::WatchdogTiming watchdog = {}, PluginHosting const &hosting = {},   // host program, on/off overrides
                std::chrono::milliseconds stats_period = 10s);
  ~DeviceManager();                                 // closes every device
  static std::vector<std::string> methods();        // the protocol's method and event names
  static std::vector<std::string> events();
  std::vector<std::string> plugins() const;
  ClientId connect();
  std::shared_ptr<SendQueue> queue(ClientId const &client);
  void request(ClientId const &client, nlohmann::json const &message);   // one text message of the protocol; never blocks
  void disconnect(ClientId const &client);
};
}
```

Text messages stay `nlohmann::json` in the queue until the sender dumps them. The WebSocket handler calls `connect` on
open, `request` per message, `disconnect` on close, and runs a sender thread over `queue(client)->pop`.

## Process host

A plugin runs in the server, or in `rfb-plugin-host` (`sdk/host`, next to `rfb`) when an empty file
`rfbench_plugin_<name>.host` lies beside its module (`rsa`; `rfbench_add_plugin(... HOSTED)` writes it) or
`--plugin-host <name>=on` says so. The server never loads a hosted module. A `HostedDriver` starts one host per
`discover` and per `open`; the `Device` makes every model call there, while `DeviceRunner`, watchdog and layer 2 stay in
the server.

- **Channel.** A socket pair (Linux) or one-instance named pipe (Windows), reachable by the two only. Messages are
  `[uint32 length][kind][payload]`, JSON or a frame as the protocol's binary message. Both sides bound size (64 MiB) and
  nesting; on anything malformed the server stops the host.
- **A host that ends** gives `disconnected`, "the <name> plugin host ended unexpectedly"; a watched device closes and
  opens again in a new host.
- **A host that hangs** is reported `unresponsive` as any device. Close or shutdown asks the running call to stop and
  stops the host 3 s later (SIGTERM, then SIGKILL); a close that does not end is stopped after 3 s, a discovery 0.5 s
  after its deadline. A hung `open` ends only with the server, and holds up the other opens of its plugin until then.
- **Sessions that take time to end.** After a `Device` is destroyed or an `open` failed, the host waits for
  `Driver::wait_until_released` (up to 30 s) before it answers or ends; the server waits up to 35 s. Such a close holds
  one pool worker; other devices stay usable, the closing one is no longer listed, and its open waits.
- **Stop during `acquire`.** The host returns the stop reason its plugin saw last; when that was `pause` and the
  server's stop is `idle` by then, the server calls once more so that the plugin sees `idle`.
- **Windows paths.** `rfb` and `rfb-plugin-host` use the UTF-8 code page (manifest, Windows 10 1903+), so paths cross
  the channel in UTF-8.
- **The server ends** (also killed): Linux hosts get SIGKILL (parent-death signal), Windows ones end with their job
  object.

## Threads

| Thread | Owner | Does |
| --- | --- | --- |
| civetweb workers (8) | civetweb | parse, check and enqueue requests; never call a `DeviceRunner` method that waits |
| worker pool (4) | server | `devices.discover` (5 s deadline), `device.open` (may take minutes), `device.close` |
| one per device | `DeviceRunner` | every call into the plugin; `RunnerEvents` callbacks |
| one per device | `DeviceRunner` watchdog | unresponsive check |
| one per client | server | sends that client's messages |
| one per calibration or manual step | server | module, VNA sweeps, restore (`calibration_sequence.cpp`) |
| one for discovery answers | server | `Announcer`, only while announced |
| one per level calibration | server | generator and receiver, restore (`level_sequence.cpp`) |
| one per response run | server | generator and receiver, restore (`response_sequence.cpp`) |
| one per measurement run | server | the steps of a run, their judging, restore (`run_sequence.cpp`); no client owns it |
| one per recording | server | writes IQ frames and metadata (`recorder.cpp`) |
| one per computation on IQ | server | spectrum or views of one `iq` stream with one set of settings, then its clients' layer 2 (`iq_streams.cpp`) |

- **Request handling.** The data handler decodes JSON and calls the device manager; a message split over WebSocket
  frames is put together first, and one above 32 MiB closes the connection. `read`, `write`, `run`, `cancel` only
  enqueue on the `DeviceRunner`; their `done` builds the response. `device.run` assigns `oN` and records (`oN`, client,
  `OperationId`) under the manager mutex, where `progress` and `done` look it up.
- **Device manager.** Clients are `std::shared_ptr`; a `done` holds a `std::weak_ptr` and drops the response of a gone
  client. One mutex guards the open devices, watcher sets and per-device cache (schema, merged values, settings
  sequence, `busy`, `unresponsive`). `DeviceRunner` enqueue methods are called while holding it, after the entry was
  found; `close()` and plugin calls never. A `read` that reached the device updates the cache, and differences go to
  every watcher.
- **Host.** One per open attempt, created before `Driver::open` with the assigned device id. `log` is thread safe and
  queues `device.log` (`debug` and above) to the watchers, during `open` to the asking client.
- **Events.** `RunnerEvents` update the cache, encode once and push to every watcher. A frame is encoded once, only when
  a client receives that stream. Steady-clock times become UTC; `time_point::max()` is `until: null`. The `device.run`
  response is queued before the mutex is released, the `device.watch` response before the cached `device.schema`,
  `device.values`, `device.busy` and `device.unresponsive`. A second `device.watch` only changes stream choices.
- **Send queue** ([protocol](protocol.md#delivery)): text is never dropped; `latest` holds one frame, `all` up to
  `SendQueue::all_max_frames` and `all_max_bytes`. `pop` takes one frame of the front stream and moves it back. A push
  never waits. A new `device.values` is merged into the queued one only when that is the last queued text of that
  device; one caused by a write is queued before the write's response, as the runner emits it before `done`.
- **Open.** An open address, or one whose plugin and non-empty serial match an open device, returns its id. The serial
  is the one discovery gave, remembered for the run; an unlisted address is first asked of its plugin's `discover` (as a
  configured address), on the pool. An address being opened counts as open (the second request gets the first's result);
  an open of a closing entry waits until the runner closed and `device.closed` is out. One mutex per driver surrounds
  `Driver::open`. The entry is inserted before the runner exists; until its first `schema` other requests see
  `no_such_device`, `devices.list` omits it, and shutdown waits for it. `device.open` answers after the cache is filled,
  or with the `closed(error)` that came first.
- **Closed.** `closed(error)` sends `device.closed` to the watchers, then a pool task removes the entry and calls
  `close()`; `closed(nullopt)` only sends. A `device.close` that leaves other
  users only unwatches; otherwise it marks the entry closing, answers at once, and a pool worker
  calls `close()` (sending `device.closed`) before the entry leaves and waiting opens run. An entry that closed itself
  frees its id at once. `close()` is always called without the mutex, holding a `shared_ptr` to the entry until it
  returns; the runner thread never destroys its own runner.
- **Calibration.** `detect`, `run` and manual steps run on a thread that calls the runners and waits, so the sequence
  reads top to bottom; a cancel or lost device ends every wait. Both entries point to the run (writes, actions, close:
  `busy`) and the VNA is watched meanwhile. The `frame` event hands raw frames to a running calibration and replaces
  them with corrected ones when one is active, ahead of layer 2. A sweep counts for a standard only when it started
  after the module confirmed the switch and the VNA answered a read (`arrival - (time - time_start)`, one clock).
  Shutdown cancels and joins these threads before the runners close. The manual calibration is data of the `DeviceEntry`
  (`calibration_manual.cpp`), checked against its held settings wherever the value cache changes. Level calibration uses
  the same run record; the `frame` event queues its raw IQ and corrects dBFS frames, computed ones included, ahead of
  layer 2.
- **Layer 2.** Each `DeviceEntry` holds, under the mutex, a `measure::Processor` per (client, stream) with settings (the
  state of the traces) and a `measure::Memory` per (client, stream): four memories per trace and the last processed frame,
  created by the first frame delivered or the first `measure.load`. Both drop on unwatch or disconnect. The `frame`
  event runs the processors on the runner thread and encodes a frame per processed client; the raw frame is encoded
  once, only when needed. The entry keeps the last raw frame per stream for the `measure.load` checks.
- **Computed streams.** `on_schema` adds `S.spectrum`, `S.time`, `S.constellation`, `S.ccdf`, `S.demod`, `S.audio` and keeps two
  more schemas: the one computing threads read IQ with, and the one layer 2 reads results with (tagging RBW, ENBW ratio,
  detector). The fan-out only queues the shared IQ frame per (stream, settings) wanted, starting and ending threads;
  views and demodulation with equal settings share one. The queue holds at most 4 Mi samples; past that blocks drop and
  the next frame has `gap`, so slow computing never delays the device. A thread computes without a lock, takes the mutex
  to deliver; threads are joined outside it.
- **Recording** watches its device, so it acquires without clients. The fan-out queues IQ for the writer before anything
  a client asked for; past 128 MiB a frame is dropped and the next starts a segment with a gap. The writer replaces the
  metadata through a temporary file, every 500 ms while something changed; the manager never joins it under the mutex.
- **Disconnect** removes the client from all watcher sets (`unwatch` each), cancels its calibration, joins its sender.
- **Shutdown** (SIGINT, SIGTERM): stop accepting, stop civetweb; `~DeviceManager` stops the worker pool, then closes
  every runner. A running `Driver::open` then sees `close` from its `Progress`.

## Tests

- `DeviceManager` with the sim module (`$<TARGET_FILE_DIR:rfbench_plugin_sim>`) on real time: open
  `sim:analyzer?speed=1000`, `connect`, `request`, wait on `queue(client)->pop` with a 5 s limit. Other modules in that
  directory may discover real devices, so assert only on `sim:` entries.
- The server in-process on port 0 (`mg_get_server_ports`), clients with civetweb's `mg_connect_websocket_client`.
- The command line through the `rfb` binary as a child process.
- Events the sim cannot raise (`device.opening`, `device.log`, `device.unresponsive`, `device.progress`, errors of
  `operation.done`, `device.read`, `device.write`) and the device id rule: the test-only `evtest` module
  (`server/tests/evtest_plugin.cpp`, never loaded by `rfb`), with watchdog spans lowered to 200 ms.
- The `ProtocolDoc` test compares `DeviceManager::methods()` and `events()` with the first backticked name of each row
  of [protocol](protocol.md)'s "Methods" and "Events" tables: a new message needs its row.
- Measurement math on synthetic frames: `measure/tests/`.
