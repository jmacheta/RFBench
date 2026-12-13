# Writing a device plugin

A plugin serves one device family. It lives in `plugins/<name>/`, depends only on `sdk/device` and `sdk/transport`, and is
documented in `doc/plugins/<name>.md`. Read [the device model](device_model.md) first.

## Layout

```
plugins/<name>/
  CMakeLists.txt          project(<name>), the static library rfbench_<name>, rfbench_add_plugin(<name> SOURCES src/plugin.cpp), the tests
  src/                    one file per concern; the sim plugin (plugins/sim/src/) is the example
  src/include/rfbench/plugins/<name>/
                          the public header: the address options, the factory and the Driver class
  src/include_private/    the private header: the device class, the inline helpers, the using-declarations
  tests/
    ut_<name>.cpp         unit tests on recorded sessions (replay), no hardware
    hw_<name>.cpp         hardware tests, label "hardware"
    data/*.jsonl          recorded sessions
doc/plugins/<name>.md     the device: identity, connection, schema table, quirks, coverage, tests
```

`plugins/CMakeLists.txt` lists the plugin directories; a plugin is added there and nowhere else.

Every source except `src/plugin.cpp` is in the static library `rfbench_<name>` (`POSITION_INDEPENDENT_CODE ON`, hidden
visibility, PUBLIC `rfbench_device` and `src/include` as the public include path, PRIVATE `src/include_private`); the
module and the test executables link it.
A test `The<Name>ModuleLoads` loads the built module with `PluginLibrary::load` and runs `discover`. The device is reached
through a function that takes what a test must inject, for example
`Result<std::unique_ptr<device::Device>> open_tinysa(std::unique_ptr<transport::Stream> stream, device::Host &host,
device::Progress &progress)`: `Driver::open` opens the `SerialPort`, wraps it with `record` when asked and calls it; tests
pass `transport::replay(file)`.

## Steps

1. **Device facts.** Write `doc/plugins/<name>.md` sections 1–3 first ([template](plugins/TEMPLATE.md)): identity and
   connection, the command set, and the quirks known so far. Ask the device itself where it can tell (`help`, `*IDN?`,
   `SYST:HELP:HEAD?`); never send commands from the document's "never send" list.
2. **Schema.** List every function of the device in the schema table of the document: id, type, unit, range, access,
   `shapes_data`, tag, the command that reads it and the one that sets it. Mark what is not implemented yet with `—`.
3. **Driver.** `discover` from the `DiscoveryContext` without opening anything that does not match; `open` parses the address
   with `parse_address`, wraps the stream with `record` when the `record` option is given, brings the device into a known
   state and reads all values. When `host.log_level()` is `Level::trace` it wraps the stream with `traced`, outside the
   recording, and logs its lines at `trace` through `host.log`.
4. **Device.** `schema`, `read`, `write` (with read-back and `changed`), `run`, `acquire` (one frame per sweep or block with
   all its channels, provenance and the settings sequence; `busy_until` while the device is deaf; status values with
   `changed`).
5. **Tests.** Record sessions on the device (`?record=<file>` in the address) and replay them in unit tests; write hardware
   tests for what replay cannot show (timing, real levels). Follow [the hardware bench rules](development/hardware_bench.md).
   A plugin on a vendor library has no byte stream to record: it calls the library through a struct of function pointers,
   and its unit tests run on a scripted fake of that struct (until device model §12's recording of any device exists).
6. **Coverage.** Keep the schema table of the document in step with the code.

## Transport

`rfbench_transport` gives a plugin byte streams with timeouts. Every call returns `std::expected<T, transport::Error>`;
`transport::Status` maps to `device::Code` as in [device model §4.6](device_model.md#46-errors-and-lost-devices).

| Header (`rfbench/transport/`) | Use |
| --- | --- |
| `stream.hpp` | `Stream`: `write(data)`, `read_until(delimiter, timeout)`, `discard_input()`; the base of all transports |
| `serial_port.hpp` | `SerialPort::open(path, baud)`, exclusive |
| `tcp_socket.hpp` | `TcpSocket::connect(host, port, timeout)` |
| `scpi.hpp` | `Scpi` over a stream: `write`, `command`, `query`, `check_errors` (error queue or `*ESR?`), `poll` for completion, `read_reply`; a late reply to an abandoned query is discarded; its `is_aborted` callback ends a wait early, and a dialect with `abort_grace` first waits that long for the reply of the call it aborts and drops it (default 0; the LibreVNA sets 50 ms); binary blocks (`#4...`) are not supported by `Scpi`; the FSH reads them from the stream directly (fsh.md §2d) |
| `usb_serial.hpp` | Linux: `list_usb_serial_ports()` and `list_usb_devices()` from sysfs; discovery gets both in `DiscoveryContext` |
| `process.hpp` | `ChildProcess`: start a helper program, stop it |
| recording (in `stream.hpp`) | `record(stream, file)` wraps a stream and writes every exchange to JSONL; `replay(file)` returns a stream that plays it back |
| tracing (in `stream.hpp`) | `traced(stream, sink)` wraps a stream and reports every write and every successful read to `sink`, one line each, for the log at `Level::trace` |

## Rules

- Everything the device can do goes into the schema eventually; an MVP plugin may start with the functions listed in its
  plan step, and the document shows the rest as not implemented.
- No limits beyond the device's own: a value the device accepts is sent. Reject only what the device would silently
  misinterpret.
- Never block longer than the plugin's I/O timeout without calling `busy_until` first.
- Never open a port or address that discovery did not match, and never probe ports on a timer.
- The plugin keeps a copy of what it set only for values the device cannot report; everything else is read from the device.
- No exceptions escape plugin methods; return `Error`.
