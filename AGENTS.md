# AGENTS.md

RFBench is a server (`rfb`, C++26) that controls RF instruments through plugins, and a web UI (Svelte 5, `webui/`) drawn from
each device's own description of itself.

Notes for maintainers (architecture, conventions, instrument commands, bench rules) are in the local `doc/internal/`, if it
exists: read its `README.md` first.

## Where the code is

| Path | What |
| --- | --- |
| `sdk/` | device model, transports, plugin host, conformance suite |
| `plugins/<name>/` | one device family each; `sim` is the pattern to copy ([writing a plugin](doc/plugin_guide.md)) |
| `measure/` | markers, traces, limits, calibration, IQ: pure functions, no devices |
| `server/` | sessions, [protocol](doc/protocol.md), recordings |
| `webui/` | the web UI |

## Commands

```sh
cmake --preset native-linux                              # once per checkout
cmake --build --preset native-linux-debug
ctest --preset native-linux -LE "hardware|hw_long" -j8   # everything that needs no instrument
ctest --preset native-linux -R <Suite>                   # one component while you work
cd webui && npx vitest run && npx svelte-check           # the UI without a browser
./build/native-linux/Debug/rfb serve --port 8081         # sim:analyzer, sim:vna and sim:receiver are always listed
```

Formatters, clang-tidy, sanitizers and Windows: [building](doc/building.md).

## Rules that are easy to break

- **The UI knows no device.** A control appears because the schema describes it. No plugin name or device model in `webui/src`.
- **What the core can do, the UI offers, and nothing else.** Golden files and `coverage.test.ts` hold this. After a deliberate change of a
  schema or the protocol: `RFBENCH_UPDATE_GOLDEN=1 ctest --test-dir build/native-linux -C Debug -R 'ConformanceSchema|ProtocolGolden'`,
  then look at the diff.
- **The server orders and writes, `measure` calculates and judges**: no level, limit, unit or verdict is computed in `server/` or `webui/`.
- **A write reports what the device read back**, not what was asked: `applied`, `coerced` or `rejected`.
- **Comments and UI texts are short and plain**, only where the code or a label does not say it already.
- **Opening a device changes nothing on it**, and an output never comes on by itself.
- **A changed header can break files you did not touch**: run clang-tidy on what includes it too.
- **Windows is built by CI with MSVC**: `json{x}` with one element is a copy there; write `json::array({x})` or `json(x)`. An iterator is not a pointer.
- **Never send a command listed as "never send"** for an instrument. Some of them erase its calibration.

## Before you say it is done

1. A new behaviour has a test, and you saw that test fail with the behaviour broken.
2. Build, tests, formatters and clang-tidy are clean; a UI change was looked at in a browser, light and dark.
3. The documentation of what you changed says what is true now: short, no dates, plans or history.
4. You say plainly what you did not verify, above all on hardware.
