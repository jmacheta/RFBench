# Writing a device plugin

A plugin serves one device family. The web UI and the protocol need nothing else: they draw what the plugin's schema
describes. Start by copying `plugins/sim`.

## What you implement

| Type | Where | What |
| --- | --- | --- |
| `Driver` | `rfbench/device/device.hpp` | `discover` lists instruments, `open` returns a `Device` |
| `Device` | `rfbench/device/device.hpp` | `schema`, `read`, `write`, `run`, `acquire` |
| `RFBENCH_PLUGIN(YourDriver)` | `rfbench/device/plugin.hpp` | the module's entry point, in one source file |

The comments in these headers say what every call must do. A plugin depends only on `sdk/device` and `sdk/transport`.
It is built into the server's version: the module is refused when its ABI version or C++ library differ.

## Layout

```text
plugins/<name>/
  CMakeLists.txt    the static library rfbench_<name>, rfbench_add_plugin(<name> SOURCES src/plugin.cpp), the tests
  src/              one file per concern
  src/include/      the public header: address options, the factory, the Driver
  tests/            unit tests, conformance.cpp, hardware tests
  fuzz/             fuzz targets of your parsers
```

Add the directory to `plugins/CMakeLists.txt`; add it only when `find_package` succeeds if it needs a library that not every
build machine has.

## The schema

- One parameter for everything the device can do: id, type, unit, range or list, access, `shapes_data` (does it change the
  data?).
- A **tag** says what a parameter means (`spectrum.center`, `generator.output`, `device.max_input_level`). Markers,
  measurements and the web UI find things by tag, so tag everything that has one. The list, with the expected id and unit of
  each, is in `sdk/conformance/src/schema_check.cpp`.
- A parameter without a tag goes to a section of the web UI by naming its group: `frequency`, `bandwidth`, `amplitude`,
  `sweep`, `trigger`, `position`, `setup`, `traces`, `markers`, `measure`, `generator`. Declare the group in `schema.groups`.
  `advanced` hides a rarely used one under *More*; `applies_when` hides one that has no effect now.
- Frames carry every `shapes_data` value (provenance) and the settings sequence of the write they follow.

## Behaviour

- **Opening changes nothing on the instrument, and an output never comes on by itself.**
- A write reports what the device read back: `applied`, `coerced` or `rejected`, and every value that changed with it.
- Send what the device accepts; add no limits of your own. Reject only what it would silently misread.
- Keep your own copy only of values the device cannot report.
- Before blocking longer than the I/O timeout, call `busy_until`. Stop `acquire` quickly when asked.
- Discover only what matches: no port or address is opened or probed otherwise.
- No exceptions leave a plugin call; return an `Error`.
- Never send a command that erases or changes what the instrument keeps (calibration, firmware, factory settings). Write
  the list of such commands down and check it in a test.

## Helpers

- `rfbench/transport/`: `Stream`, `SerialPort`, `TcpSocket`, `UdpSocket`, `Scpi`, USB listing, child processes. `record(stream, file)`
  writes a session to JSONL, `replay(file)` plays it back.
- `rfbench/device/helpers.hpp`: finding parameters, comparing values, window math, building parameters, checking a write
  against the schema, the data directory.
- `rfbench/device/scpi_instrument.hpp`: for SCPI instruments, a setting is one table row.

A plugin around a vendor library that may hang or crash is built with `HOSTED` and then runs in a process of its own.

## Tests

1. **Unit tests** replay sessions recorded on the instrument (open it with `?record=<file>` appended to the address). A plugin
   on a vendor library calls it through a struct of function pointers, and its tests use a scripted fake.
2. **Conformance** (`tests/conformance.cpp`, `RFBENCH_CONFORMANCE_SUITE`) runs nine checks on an offline device, without
   hardware: schema, open and close change nothing, read, write, acquire, stop, errors, module loading, random writes. The
   fields of its `Fixture` are documented in `sdk/conformance/src/include/rfbench/conformance/suite.hpp`. A plugin may opt out
   of a check, except errors and module loading, with a one-line reason.
3. **Hardware tests** (label `hardware`) cover what a replay cannot, such as timing and real levels, and leave the
   instrument as they found it.
