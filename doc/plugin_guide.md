# Writing a device plugin

A plugin serves one device family. It lives in `plugins/<name>/`, depends only on `sdk/device` and `sdk/transport`, and is
documented in `doc/plugins/<name>.md`. Read [the device model](device_model.md) first.

## Layout

```
plugins/<name>/
  CMakeLists.txt          rfbench_add_plugin(<name> SOURCES ...) and the tests
  <name>_plugin.cpp       Driver, Device, RFBENCH_PLUGIN(...)
  *.cpp / *.hpp           more sources when the plugin grows past ~1500 lines
  tests/
    ut_<name>.cpp         unit tests on recorded sessions (replay), no hardware
    hw_<name>.cpp         hardware tests, label "hardware"
    data/*.jsonl          recorded sessions
doc/plugins/<name>.md     the device: identity, connection, schema table, quirks, coverage, tests
```

`plugins/CMakeLists.txt` lists the plugin directories; a plugin is added there and nowhere else.

## Steps

1. **Device facts.** Write `doc/plugins/<name>.md` sections 1–3 first ([template](plugins/TEMPLATE.md)): identity and
   connection, the command set, and the quirks known so far. Ask the device itself where it can tell (`help`, `*IDN?`,
   `SYST:HELP:HEAD?`); never send commands from the document's "never send" list.
2. **Schema.** List every function of the device in the schema table of the document: id, type, unit, range, access,
   `shapes_data`, tag, the command that reads it and the one that sets it. Mark what is not implemented yet with `—`.
3. **Driver.** `discover` from the `DiscoveryContext` without opening anything that does not match; `open` brings the device
   into a known state and reads all values.
4. **Device.** `schema`, `read`, `write` (with read-back and `changed`), `run`, `acquire` (frames with provenance and the
   settings sequence, `busy_until` while the device is deaf).
5. **Tests.** Record sessions on the device (`?record=<file>` in the address) and replay them in unit tests; write hardware
   tests for what replay cannot show (timing, real levels). Follow [the hardware bench rules](development/hardware_bench.md).
6. **Coverage.** Keep the schema table of the document in step with the code.

## Transport

`rfbench_transport` gives a plugin byte streams with timeouts and an abort flag:

| Header (`rfbench/transport/`) | Use |
| --- | --- |
| `stream.hpp` | `Stream`: write, read with timeout, read until a delimiter; the base of all transports |
| `serial_port.hpp` | `SerialPort::open(path, baud)`, exclusive |
| `tcp_socket.hpp` | `TcpSocket::connect(host, port, timeout)` |
| `scpi.hpp` | `Scpi` over a stream: command, query, binary block (`#4...`), error queue (`SYST:ERR?`), late reply handling |
| `usb_serial.hpp` | Linux: USB serial devices with VID, PID, serial, manufacturer, product and tty path, from sysfs |
| `process.hpp` | `ChildProcess`: start a helper program, stop it |
| recording (in `stream.hpp`) | wrap a stream to record every exchange to JSONL, or replay a recording as a stream |

## Rules

- Everything the device can do goes into the schema eventually; an MVP plugin may start with the functions listed in its
  plan step, and the document shows the rest as not implemented.
- No limits beyond the device's own: a value the device accepts is sent. Reject only what the device would silently
  misinterpret.
- Never block longer than the plugin's I/O timeout without calling `busy_until` first.
- Never open a port or address that discovery did not match, and never probe ports on a timer.
- The plugin keeps a copy of what it set only for values the device cannot report; everything else is read from the device.
- No exceptions escape plugin methods; return `Error`.
