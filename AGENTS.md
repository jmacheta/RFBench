# AGENTS.md

RFBench is a server (`rfb`, C++26) that controls RF instruments through plugins, and a web UI (Svelte 5, `webui/`) drawn from
each device's own description of itself. Read this page, then only the documents your task needs.

## Where things are

| Path | What | Read before changing it |
| --- | --- | --- |
| `sdk/` | device model, transports, plugin host, conformance suite | [device model](doc/device_model.md) |
| `plugins/<name>/` | one device family each; `sim` is the pattern to copy | [plugin guide](doc/plugin_guide.md), `doc/plugins/<name>.md` |
| `measure/` | markers, traces, limits, calibration, IQ: pure functions, no devices | [measurement](doc/measurement.md) |
| `server/` | sessions, WebSocket protocol, recordings | [server](doc/server.md), [protocol](doc/protocol.md) |
| `webui/` | the web UI | [web UI](doc/webui.md) |
| everything | components and who may include whom | [architecture](doc/architecture.md) |

Always: [conventions](doc/development/conventions.md). With instruments: [hardware bench](doc/development/hardware_bench.md).

## Commands

```sh
cmake --preset native-linux                              # once per checkout
cmake --build --preset native-linux-debug
ctest --preset native-linux -LE "hardware|hw_long" -j8   # everything that needs no instrument
ctest --preset native-linux -R <Suite>                   # one component while you work
cd webui && npx vitest run && npx svelte-check           # the UI without a browser
./build/native-linux/Debug/rfb serve --port 8081             # look at it: sim:analyzer, sim:vna and sim:receiver are always listed
```

Formatters, clang-tidy, sanitizers, Windows and benchmarks: [building and testing](doc/development/building_and_testing.md).

## Rules that are easy to break

- **The UI knows no device.** A control appears because the schema describes it. No plugin name or device model in `webui/src`;
  if the UI lacks something, the schema or the device model lacks it.
- **What the core can do, the UI offers, and nothing else.** Golden files and `coverage.test.ts` hold this. After a deliberate change of a
  schema or the protocol: `RFBENCH_UPDATE_GOLDEN=1 ctest --test-dir build/native-linux -C Debug -R 'ConformanceSchema|ProtocolGolden'`,
  then look at the diff.
- **The server orders and writes, `measure` calculates and judges**: no level, limit, unit or verdict is computed in `server/` or `webui/`.
- **A write reports what the device read back**, not what was asked: `applied`, `coerced` or `rejected`.
- **Comments and UI texts are short and plain**, only where the code or a label does not say it already.
- **Opening a device changes nothing on it**, and an output never comes on by itself.
- **A changed header can break files you did not touch**: run clang-tidy on what includes it too.
- **Windows is built by CI with MSVC**: `json{x}` with one element is a copy there; write `json::array({x})` or `json(x)`. An iterator is not a pointer.
- **Never send a command listed under "never send"** in a plugin document. Some of them erase an instrument's calibration.

## Before you say it is done

1. A new behaviour has a test, and you saw that test fail with the behaviour broken.
2. Build, tests, formatters and clang-tidy are clean; a UI change was looked at in a browser, light and dark.
3. The document of the part you changed says what is true now: no dates, plans or history, at most 1000 lines.
4. You say plainly what you did not verify, above all on hardware.
