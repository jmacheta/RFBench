# Server internals

The server (`server/`, executable `rfb`) loads plugins, runs one `DeviceRunner` per open device, and speaks
[the protocol](protocol.md) to clients. It depends on `sdk/device` and civetweb.

## Files at run time

| What | Build tree | Found by `rfb` at |
| --- | --- | --- |
| `rfb` | `build/<preset>/<Config>/rfb` | — |
| plugin modules `rfbench_plugin_<name>.so` | `build/<preset>/<Config>/plugins/` | `<directory of rfb>/plugins/`, or every `--plugins <dir>` given |
| web UI files | `build/<preset>/<Config>/webui/` | `<directory of rfb>/webui/`, or `--webui <dir>` |

- `cmake/rfbench_plugin.cmake` (step P1a, included by the root `CMakeLists.txt`) defines
  `rfbench_add_plugin(<name> SOURCES ... [OUTPUT_DIRECTORY <dir>])`: a `MODULE` library named `rfbench_plugin_<name>`,
  linked to `rfbench_device` and `rfbench_transport`, hidden visibility, output directory
  `${CMAKE_BINARY_DIR}/$<CONFIG>/plugins` unless `OUTPUT_DIRECTORY` is given (test modules use
  `${CMAKE_CURRENT_BINARY_DIR}` so that `rfb` never loads them). The root `CMakeLists.txt` sets `CMAKE_RUNTIME_OUTPUT_DIRECTORY` to
  `${CMAKE_BINARY_DIR}/$<CONFIG>`.
- Tests find modules through `$<TARGET_FILE:...>` passed as a compile definition or argument, never through a fixed path.
- A module that fails to load is logged with the reason and skipped; the others load.

## Command line

| Command | Does |
| --- | --- |
| `rfb devices [--plugins <dir>] [--address <a>]...` | loads plugins, runs discovery once (5 s deadline), prints one line per device: address, label, serial, `in use` |
| `rfb serve [--port <n>] [--bind <ip>] [--plugins <dir>] [--webui <dir>] [--address <a>]...` | serves the protocol and the web UI; port 8080 and bind `127.0.0.1` by default |

`--address` adds a configured address to discovery (`DiscoveryContext::configured`), e.g. `--address fsh:192.168.11.117`.

## civetweb

`cmake/requirements.cmake` adds civetweb v1.16 with CPM (`GITHUB_REPOSITORY civetweb/civetweb`, `GIT_TAG v1.16`) and the
options `CIVETWEB_ENABLE_WEBSOCKETS ON`, `CIVETWEB_ENABLE_SSL OFF`, `CIVETWEB_BUILD_TESTING OFF`,
`CIVETWEB_ENABLE_SERVER_EXECUTABLE OFF`, `CIVETWEB_ENABLE_ASAN OFF`, `BUILD_SHARED_LIBS OFF`, and the server links the
target `civetweb-c-library`. The server uses the C API (`civetweb.h`) only. Step P4b checks the option and target names
against civetweb's CMake files and corrects this document if one differs. civetweb v1.16 needs
`CMAKE_POLICY_VERSION_MINIMUM 3.5` under CMake 4 or newer, which `cmake/requirements.cmake` sets around its `CPMAddPackage`
only. The tsan preset suppresses the two civetweb stop-flag races (`race:mg_close_connection`, `race:mg_stop`) and the master thread's socket close at stop (`race:close_all_listening_sockets`) through
`cmake/tsan-suppressions.txt`.

## Layout

`server/` builds the static library `rfbench_server` (headers `server/include/rfbench/server/device_manager.hpp` for the core
API, `http_server.hpp` for P4b) and the executable `rfb` (`server/main.cpp`, P4c). P4b adds:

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

## Core API (P4a2)

The core is independent of civetweb: P4a2 tests it with in-memory clients, P4b connects it to WebSockets.

```cpp
namespace rfbench::server {
using ClientId = std::string;                       // "c1", "c2", ... (returned by hello)

using EncodedFrame = std::shared_ptr<std::string const>;   // device::encode_frame output, shared by all clients
using Outgoing = std::variant<nlohmann::json, EncodedFrame>;

class SendQueue {                                   // one per client; thread safe
public:
  void push_text(nlohmann::json message);           // merges device.values as in "Send queue per client"
  void push_frame(std::string const &device, device::Id const &stream, EncodedFrame frame);
  void set_streams(std::string const &device, std::map<device::Id, std::string> modes, bool only_new = false);   // "latest", "all", "none"; only_new keeps the streams that have a mode
  bool wants(std::string const &device, device::Id const &stream) const;   // true when the client receives that stream
  std::optional<Outgoing> pop(std::chrono::milliseconds timeout);  // text first in order, then frames; nullopt on timeout or close
  void close();
};

class DeviceManager {
public:
  DeviceManager(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured);   // runners get a SteadyClock
  ~DeviceManager();                                 // closes every device
  std::vector<std::string> plugins() const;
  ClientId connect();
  std::shared_ptr<SendQueue> queue(ClientId const &client);
  void request(ClientId const &client, nlohmann::json const &message);   // one text message of the protocol; never blocks
  void disconnect(ClientId const &client);
};
}
```

Text messages stay `nlohmann::json` in the queue until the sender dumps them. P4b's WebSocket handler calls `connect` on
open, `request` per text message, `disconnect` on close, and runs the client's sender thread over `queue(client)->pop`.

## Threads

| Thread | Owner | Does |
| --- | --- | --- |
| civetweb workers (`num_threads` 8) | civetweb | parse a request, check it, enqueue it; never call a `DeviceRunner` method that waits |
| worker pool (4 threads) | server | `devices.discover` (5 s deadline), `device.open` (`Driver::open` may take minutes), `device.close` |
| one per device | `DeviceRunner` | every call into the plugin; `RunnerEvents` callbacks |
| one per device | `DeviceRunner` watchdog | unresponsive check |
| one per client | server | sends that client's messages |

- **Request handling.** A civetweb data handler decodes the JSON and calls the device manager. `read`, `write`, `run` and
  `cancel` go to `DeviceRunner` methods, which only enqueue; their `done` callback builds the response and puts it in the
  client's send queue. For `device.run` the manager assigns `oN`, calls `DeviceRunner::run` and records (`oN`, client,
  `OperationId`) under the manager mutex; `progress` and `done` look the operation up under the same mutex.
- **Host.** One per open attempt, created before `Driver::open` with the device id the manager assigns at that moment.
  `log` is thread safe: it takes the manager mutex and queues `device.log` to that device's watchers; during `open` it goes to
  the client that asked to open. `data_directory()` creates `$XDG_DATA_HOME/rfbench/<plugin>` on first call.
- **Delivery modes.** P4a2 implements `latest` and `none`; `all` comes with step P8, and until then the server treats it as
  `latest`.
- **Discovery.** `devices.discover` runs one task per driver on the pool with one shared 5 s deadline.
- **Device manager.** Clients are held by `std::shared_ptr`; a `done` callback captures a `std::weak_ptr` and drops the
  response when the client is gone. One mutex guards the table of open devices, the control holders, the watcher sets and the per-device
  cache (last schema, merged values, last settings sequence, the last `busy` and `unresponsive` state). The enqueue methods of `DeviceRunner` (`read`, `write`, `run`, `cancel`, `watch`, `unwatch`) are called while holding it,
  after the entry was found in the table; `close()` and plugin calls never are.
- **Events.** `RunnerEvents` callbacks update the cache, encode the event once and add it to the send queue of every watcher.
  A frame is encoded once in the `frame` event, only when at least one client receives that stream (`latest` or `all`), and
  the bytes are shared by all clients. Steady-clock times (`busy` until) are converted to UTC when encoded; `time_point::max()` is encoded as `until: null`.
  The `device.run` response is queued before the manager mutex is released, and the `device.watch` response before the
  cached schema and values.
- **Send queue per client.** A text queue (never dropped) and, per (device, stream), a frame slot (`latest`) or a queue of
  at most 1024 frames (`all`) as the client chose in `device.watch`. A new `device.values` is merged per id into the queued
  one only when that is the last queued text message of the same device. The sender thread waits on a condition variable, sends text messages first in order, then the frame slots,
  with `mg_websocket_write`. A `device.values` caused by a write is queued before the write's response because the runner
  emits it before calling `done`.
- **Open.** Before calling `Driver::open` the manager returns the id of the open device when the address is open, or when
  its plugin and serial (from the last discovery) match an open device (one device reachable at two addresses); an empty
  serial never matches. An address being opened counts as open: a second request for it is recorded in the entry and answered with that
  open's result. The
  manager inserts the table entry before constructing the runner. `device.open` answers after the runner's first `schema`
  event has filled the cache; if the runner emits `closed(error)` first, `device.open` answers with that error and the entry
  is removed. The manager holds one mutex per driver around `Driver::open`. The entry is inserted when the open starts, without a
  runner; until its first `schema` event every request other than a second open of the same address treats it as absent
  (`no_such_device`), `devices.list` leaves it out, and shutdown waits for the open through the worker pool.
- **Closed.** The table holds each `DeviceRunner` by `std::shared_ptr`. `closed(error)` (the device closed itself) sends
  `device.closed` with the error to the watchers, then posts a task to the worker pool that removes the entry, calls `close()` and drops the pointer. `closed(nullopt)` only sends
  `device.closed` to the watchers. Every close path (`device.close`, the `closed(error)` task, shutdown) takes the entry out
  of the table under the mutex and calls `close()` only if it was the one that took it out, without holding the mutex. The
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

- P4a2: `DeviceManager` with the sim module (plugin directory `$<TARGET_FILE_DIR:rfbench_plugin_sim>`)
  on real time: tests open `sim:analyzer?speed=1000` so that sweeps take milliseconds (except
  `AWatchDuringALongSweepGetsTheBusyState`, which opens `sim:analyzer?speed=1`, writes `sweep_time` 600 and expects
  `device.busy` about 600 s ahead, and `CancelEndsARunningOperationAsCancelled`, which uses `speed=1` for a 5 s self test), call `connect` and `request`, and wait
  for messages with `queue(client)->pop` and a 5 s limit. Other modules in that directory may
  discover real devices on the bench, so tests assert only on `sim:` entries.
- P4b: the server in-process on port 0 (civetweb picks a free port, read back with `mg_get_server_ports`), clients with
  civetweb's client API (`mg_connect_websocket_client`).
