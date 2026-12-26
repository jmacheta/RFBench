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
    conformance.cpp       the fixture of the conformance suite (below), label "conformance"
    hw_<name>.cpp         hardware tests, label "hardware"
    data/*.jsonl          recorded sessions
  fuzz/                   fuzz targets and seeds of the plugin's parsers (development/building_and_testing.md#fuzzing)
doc/plugins/<name>.md     the device: identity, connection, schema table, quirks, coverage, tests
```

`plugins/CMakeLists.txt` lists the plugin directories; a plugin is added there and nowhere else. A plugin on a library that is not on every build
machine is added there only when `find_package` finds it, as `soapy` is.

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
   `shapes_data`, tag, the command that reads it and the one that sets it.
   A parameter without a tag that should sit in one of the web UI's chips (doc/webui.md#screens) names that chip's id
   — `frequency`, `bandwidth`, `amplitude`, `sweep`, `trigger`, `position`, `setup`, `traces`, `markers`, `measure`,
   `generator` — as its group, and the group must be declared in `schema.groups`; everything else lands in Setup.
3. **Driver.** `discover` from the `DiscoveryContext` without opening anything that does not match; `open` parses the address
   with `parse_address`, wraps the stream with `record` when the `record` option is given and reads all values. Open changes
   nothing on the device (device model §4). When `host.log_level()` is `Level::trace` it wraps the stream with `traced`, outside the
   recording, and logs its lines at `trace` through `host.log`.
4. **Device.** `schema`, `read`, `write` (with read-back and `changed`), `run`, `acquire` (one frame per sweep or block with
   all its channels, provenance and the settings sequence; `busy_until` while the device is deaf; status values with
   `changed`).
5. **Tests.** Record sessions on the device (`?record=<file>` in the address) and replay them in unit tests; write hardware
   tests for what replay cannot show (timing, real levels). Follow [the hardware bench rules](development/hardware_bench.md).
   A plugin on a vendor library has no byte stream to record: it calls the library through a struct of function pointers,
   and its unit tests run on a scripted fake of that struct.
6. **Coverage.** Keep the schema table of the document in step with the code.

## Transport

`rfbench_transport` gives a plugin byte streams with timeouts. Every call returns `std::expected<T, transport::Error>`;
`transport::Status` maps to `device::Code` as in [device model §4.6](device_model.md#46-errors-and-lost-devices).

| Header (`rfbench/transport/`) | Use |
| --- | --- |
| `stream.hpp` | `Stream`: `write(data)`, `read_until(delimiter, timeout)`, `waiting()` (input read and not yet returned), `discard_input()`; the base of all transports |
| `serial_port.hpp` | `SerialPort::open(path, baud)`, exclusive; the path is `/dev/ttyACM1` or `COM3` |
| `tcp_socket.hpp` | `TcpSocket::connect(host, port, timeout)` |
| `udp_socket.hpp`, `announce.hpp` | `UdpSocket` (broadcast, multicast, shared port), the IPv4 interfaces, and the packets of server discovery |
| `scpi.hpp` | `Scpi` over a stream: `write`, `command`, `query`, `check_errors` (error queue or `*ESR?`), `poll` for completion, `read_reply`; a late reply to an abandoned query is discarded; its `is_aborted` callback ends a wait early, and a dialect with `abort_grace` first waits that long for the reply of the call it aborts and drops it (default 0); binary blocks (`#4...`) are not supported by `Scpi`; the FSH reads them from the stream directly (fsh.md §2d) |
| `usb_serial.hpp` | `list_usb_serial_ports()` and `list_usb_devices()`, from sysfs on Linux and SetupAPI on Windows; discovery gets both in `DiscoveryContext` |
| `process.hpp` | `ChildProcess`: start a helper program, stop it; `start_with_channel` gives it a private `Channel` back |
| recording (in `stream.hpp`) | `record(stream, file)` wraps a stream and writes every exchange to JSONL; `replay(file)` returns a stream that plays it back |
| tracing (in `stream.hpp`) | `traced(stream, sink)` wraps a stream and reports every write and every successful read to `sink`, one line each, for the log at `Level::trace` |

## Shared helpers

`rfbench/device/helpers.hpp` (library `rfbench_device`) holds what every plugin needs; a plugin uses these and writes no
copy of them.

| Helper | Use |
| --- | --- |
| `find_parameter`, `find_tagged` | a parameter of a list (a schema's parameters, an action's arguments) by id or by tag |
| `find_value` | the value of an id in `Values` |
| `as_number` | the number of an int64 or double value |
| `same_value` | whether a value is unchanged (NaN equals NaN), for `changed` |
| `is_window_id` | `sweep.start`, `.stop`, `.center`, `.span` |
| `window_around` | the start and stop a written center gives inside the device's range |
| `param`, `read_only`, `described` | build a `Parameter` |
| `user_data_directory` | `$XDG_DATA_HOME/rfbench/<name>` (Windows: `%LOCALAPPDATA%`), where the server keeps files a plugin reads |
| `list_recordings`, `read_recording` (`sigmf.hpp`) | the SigMF recordings of a directory and the metadata of one |
| `check_change` | why a written entry is rejected against the current schema ([device model §4.2](device_model.md#42-read-and-write)); the plugin keeps only the checks of its own device |

`code_from_name` and `outcome_name` in `rfbench/device/json.hpp` belong to the protocol codec, which a plugin does not include.

## Running in a process of its own

A plugin whose vendor library may hang, crash or allow one connection per process is built with
`rfbench_add_plugin(<name> ... HOSTED)` and then runs in `rfb-plugin-host`
([server internals](server.md#process-host)). Nothing in its code changes; `--plugin-host <name>=off` runs it in the
server for a debugger.

## Rules

- Everything the device can do belongs in the schema; the plugin document names what is left out and why.
- No limits beyond the device's own: a value the device accepts is sent. Reject only what the device would silently
  misinterpret.
- Never block longer than the plugin's I/O timeout without calling `busy_until` first.
- Never open a port or address that discovery did not match, and never probe ports on a timer.
- The plugin keeps a copy of what it set only for values the device cannot report; everything else is read from the device.
- No exceptions escape plugin methods; return `Error`.

## Conformance suite

`sdk/conformance/` (library `rfbench_conformance`, linking GTest) runs nine parameterised checks on the device a plugin
opens offline, from the plugin's `tests/conformance.cpp`. It needs no hardware and runs in the normal test run under the
ctest label `conformance`.

| # | Check | Device model | Call order | What it checks |
| --- | --- | --- | --- | --- |
| 1 | Schema | §3, §5 | `schema()`, which sends nothing; `read` of the `unit.power` choice | ids unique; `min ≤ max` and `step ≥ 0` on ranges; `ranges` and `allowed` only on integer and real; `choices` only on choice, non-empty, with unique ids; `columns` only on table; tags only from §5, each with an id §5 names for it, the unit §5 gives that id, and the `shapes_data` §5 gives its tag, except the fixture's `shapes_data_deviations`; an action's tag is checked for its id the same way; `group` and `parent` name existing groups, and so do the `group` of streams and actions. The unit of `spectrum.ref_level` is the `tag_value` of the choice `read` returns for `unit.power`, or else the fixture's `level_unit` (§5: dBm for the analyzers, dBFS for the SDRs) |
| 2 | Open and close change nothing | §4 | `open`, `close` | every command in `sent` is in the fixture's `read_only` list |
| 3 | Read | §2, §3, §4.2 | `read({})`, then `read` of one id | every readable id reads a value of its type inside its `ranges` (edges with the fixture's `tolerance`), in `allowed` when `allowed` is non-empty, or among the choices; no value (`std::monostate`, §2) is allowed on any id |
| 4 | Write | §4.2, §6.1 | per safe id: a one-entry `write` of the safe value; then, per id, a one-entry `write` of the out-of-range value and one of the unknown id | an applied write's `changed` carries the read-back; the settings sequence after a safe write is strictly greater than the previous one (baseline: 1 after `open`, §6.1) when a `shapes_data` value changed, and unchanged otherwise; the safe value differs from the value read after `open`; an out-of-range value is `coerced` and the read-back equals the nearest range limit, or `rejected`; during the out-of-range writes answered `rejected`, `sent` grows only by `read_only` commands or by the `rejected_after_send` command for that id; an unknown id and a choice's unknown option are `rejected` and send nothing |
| 5 | Acquire | §4.5, §6 | `write` of the `running` values, then `run` of its `action` if it names one, then `acquire` until the first frame, then `idle` | frames carry the stream ids of the schema; each channel holds `x.count` values (`x.count × y.count` for 2-D data); the `x` unit is the fixture's unit for the stream; the provenance holds every readable `shapes_data` parameter; a frame's `settings_sequence` is at most the latest sequence the suite saw (from `WriteReport` or `changed`, 1 when none) |
| 6 | Stop | §4.1, §4.4, §4.5 | `write` and `run` as check 5, `acquire`, then the stop after the first frame (for `cancel`: `run` of `cancel_action`, the stop after its first progress report) | `idle`, `pause` and `close` end `acquire`; after `pause` the next `acquire` delivers a frame; `cancel` ends the action with `Code::cancelled`; each within `stop_limit`; a stop with no frame within `first_frame_limit`, or for `cancel` no progress report within it, fails |
| 7 | Errors | §4, §4.1, §4.6 | `schema()`, `read({})`, `write` of `no.such.parameter`, `run` of `no.such.action` | no exception leaves a call; the unknown action returns an error |
| 8 | Module ABI | §9, §10 | `PluginLibrary::load`, `driver()`, `discover` | the module loads; its driver reports the plugin's name; `discover` with a context whose deadline has passed returns within 100 ms, and an exception it lets out is a failure |
| 9 | Random writes | §3, §4.2, §6.1 | writes of one to three random entries, `read({})` after each, `acquire` after every tenth | every value reads what the last report said, inside its limits; the settings sequence never falls and rises with a `shapes_data` value; a frame fits the schema. `RFBENCH_RANDOM_SEED` and `RFBENCH_RANDOM_WRITES` choose other writes. A fixture that replays a recording opts out |

Check 2 compares the command strings `sent` returns, exactly. The `read_only` entries are the commands that only read or
change no state the user sees, each with the plugin-document reference that says so for a non-query.

The float tolerance of checks 3 and 4 is the fixture's `tolerance` (`{absolute, relative, doc}`, default 1e-6 and 1e-9); the device model states none. A fixture may give its own value with
a plugin-document reference.

### Fixture

`tests/conformance.cpp` builds one `Fixture` per offline device and expands the suite. The check is passed to `open` as a
`Check` enum, so a replay device picks the recording of that check's sequence; a device with no recording of it opts out
of that check with the reason "no recording of the check's sequence".

```cpp
std::vector<rfbench::conformance::Fixture> fixtures() { /* ... */ }
RFBENCH_CONFORMANCE_SUITE(fixtures)
```

| Field | Content |
| --- | --- |
| `label`, `name`, `module` | the device's label (its gtest name: `sim_analyzer`), the plugin name, the built module (`RFBENCH_UT_MODULE_<P>`) |
| `open(Check)` | opens the device for that check, with the suite's `Host` and `Progress` |
| `golden` | the name of the schema's golden file in `webui/src/lib/fixtures/` (`<golden>.json`, or `<golden>_<mode>.json` per value of the `device.mode` parameter); empty when another fixture of the plugin writes that schema. Check 1 compares the schema with the file |
| `open_mode(mode)` | opens a device that can enter this mode, when the one of `open` cannot (a replay holds one mode's commands) |
| `unreachable_modes` | `{mode, reason}`: modes no offline device enters, which get no golden file |
| `sent` | `std::function<std::vector<std::string>()>`: the commands sent, with their arguments; absent for a device without a call log, which opts out of check 2 |
| `read_only` | `{command, doc}` pairs: the commands that only read or change no user-visible state |
| `safe_writes` | per id: the value to write and an out-of-range value if the type has one; one plugin-document reference per entry |
| `rejected_after_send` | list of `{id, command, doc}`, one per id the device answers with its own error to an out-of-range value |
| `running` | a set of values that put the device into the run state of §4.5, and an optional `action` to `run` after them |
| `level_unit` | `{unit, doc}`: the level unit when the schema has no `unit.power`, or when the offline device cannot answer the read of it (a replay holds no such read) |
| `tolerance` | `{absolute, relative, doc}`: the float tolerance of checks 3 and 4, default 1e-6 and 1e-9 |
| `x_units` | the `x` unit per stream |
| `shapes_data_deviations` | `{id, shapes_data, doc}`: ids whose `shapes_data` differs from the §5 default for their tag; `ref_level` is set by the device (§5), so every fixture whose schema has it states its value here |
| `cancel_action` | `{id, arguments}` of an action that must be `long_running` and `cancellable` (§4.4); absent when the plugin has none |
| `stop_limit` | default 500 ms, from the stop request to the return; a larger value states the number and its protocol fact |
| `first_frame_limit` | default 30 s: the time a stop waits for its first frame or progress report |
| `opt_outs` | `{check, part, reason}`: `part` is `""` for the whole check, or `"cancel"` for the cancel part of check 6 |

The golden files are the same on every platform: build a schema from values, not from anything the compiler or the
platform orders or formats. After a schema change rewrite them ([conventions](development/conventions.md#the-core-and-the-web-ui)).

A parameter that has an effect only while another parameter holds certain values says so in `applies_when`
([device model §3](device_model.md#3-schema)); the web UI hides it otherwise. Check 1 fails when the named parameter or
a value does not exist.

### Opting out

A plugin opts out of a check, or of the `cancel` part of check 6, with one line of reason in `opt_outs`, like a NOLINT: the
device-model section or the plugin-document section it differs by. Checks 7 and 8 take no opt-out: `run` fails a fixture that opts out of them, and a check is never
weakened to make a plugin pass.
