# Plugin `remote`: the devices of another RFBench server

A device of another server behaves here like the same plugin loaded locally: its schema, values, writes, actions,
streams, health, log lines and errors.

## 1. Identity and connection

Address: `remote:<host>[:<port>]?inner=<address at that server>`. The port defaults to 8080 and an IPv6 address stands in
brackets (`remote:[::1]:8080?inner=sim:vna`). In `inner` the characters `?`, `&`, `=` and `%` are percent-encoded
(`remote:lab-pc?inner=sim:analyzer%3Fseed%3D2`). Each open device has a connection of its own to the `/ws` endpoint.

**No security.** The connection has no TLS and no authentication, because [the server](../server.md) has neither: whoever
reaches a server's port controls its devices. Use it on a trusted network only.

**Discovery** never scans the network. The environment variable `RFBENCH_REMOTES` (comma-separated `host[:port]`) names
the servers to ask with `devices.discover`; without it, and without a `remote:` address given with `--address`, nothing is
listed. A server of the variable lists all its devices; a server named only by `--address` addresses lists those. Devices
of the server's own `remote` plugin are left out, so discovery makes no chains and no loops. A server that does not
answer within the discovery deadline is left out with a line on standard error. A device's serial is
`<host>[:<port>]-<its serial there>`.

## 2. Protocol

The [server protocol](../protocol.md), version 1, client name `relay`. Frames are the device's raw frames; no layer-2
method is ever sent, layer 2 runs in the local server.

| Device model | At the remote server |
| --- | --- |
| `open` | `devices.list`, `device.open`, `device.take_control`, one `device.watch` and `device.unwatch` for the schema and values |
| `schema` | the last `device.schema` event |
| `read` | `device.read` with `refresh: true` |
| `write` | `device.write`, inside a `device.watch` with every stream `none` when the device is not watched |
| `run`, cancel | `device.run`, `operation.cancel`; `operation.progress` and `operation.done` |
| `acquire` | `device.watch` with `latest` for trace streams and `all` for `iq` streams (the spectra the other server computes are not in the mirrored schema: the local server computes its own); `device.unwatch` when the runner goes idle |
| close | `device.close` when this connection's `device.open` opened it, else `device.release_control`; the connection's end releases the watch |

- **Control** is taken at open when it is free and asked for again before every write and action; it is never taken
  from another client. While another client holds it, a write or action fails with `busy` and the message names the
  holder.
- A device the remote server had open before stays open after the local close. One this connection opened is closed
  again, which the server refuses when another client holds control.
- Timestamps, units, tags, `settings_sequence`, log lines, busy states, sweep progress and errors pass through; a
  frame's `sequence` is the local runner's, so an `iq` frame after one the server dropped carries `gap`.

**Errors.** `not_controller` reads as `busy`, `no_such_device` as `disconnected`, `bad_request` as `invalid_argument`. A
lost connection, a server silent for 5 s (a quiet one is pinged with `devices.list` every second), a device closed at the
server and a message that is malformed or beyond the limits are `disconnected`; a request whose answer does not come in
time is `timeout`; a server of another protocol version is `unsupported` at open. A fragmented message is joined
within the same size limits. Limits: text message 16 MiB with 32 levels of nesting, frame 64 MiB, 10000 waiting messages
or 64 MiB of them, 64 streams, 1024 waiting `iq` frames or 64 MiB (the oldest is
dropped and the next one carries `gap`); a frame counts with its size on the wire.

## 3. Quirks

- The device interface does not tell which streams the local clients want, only that the device is watched: `iq` streams
  are transferred whenever any local client watches the device.
- The remote device is watched only while the local one is, and for the length of a write or action, so it sweeps no
  more than a local device would. A change made at the remote server while nobody watches here shows at the next watch,
  write or read.
- Frame times are the remote server's clock. The calibration of the local server takes only sweeps that started after it
  asked for them by its own clock, so a relayed analyzer is calibrated only when the two clocks agree.
- A calibration active at the remote server applies to the frames that arrive; one made here is computed on top of it.
- civetweb's client allocates a message before the plugin sees its size, up to 2 GiB.
- A connect that outlasts its deadline is left to end on its own thread.
- The remote server's discovery takes part of the local deadline of 5 s; one that needs all of it is not listed.

## 4. Schema

The remote device's schema, unchanged. The plugin adds no parameter.

## 5. Tests

`plugins/remote/tests/`: the conformance suite over the sim analyzer and network analyzer of a server in the test
process, `ut_remote.cpp` against such a server and against a scripted one, the fuzz target `remote_message` for the
server's events and answers, and `webui/e2e/remote.spec.ts` with two `rfb serve` processes. No hardware.
