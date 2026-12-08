# Plan

Each step delivers one component or one part of it, ends with a commit, and passes its verification before the next step that
depends on it starts. Steps without a dependency between them may run in parallel. How a step is worked on:
[working on a step](development/working_on_a_step.md).

**Milestone M1** (after P5): the owner opens the web UI, controls the tinySA and sees its live trace.

## Dependencies

```
P1a ─ P1b ─┬─ P2 (sim) ─ P4 (server) ─ P5 (web UI) ─┬═ M1 ─ P6 (layer 2) ─ ...
           └─ P3 (tinySA) ─────────────────────────┘
```

P3 needs only P1b, so it runs in parallel with P2, P4 and P5. M1 needs P3 and P5.

## Steps

### P1a — Device SDK: types, interfaces, plugin modules

Scope: `sdk/device`: every type and interface of [device model](device_model.md) §2–§6 and §8, `RFBENCH_PLUGIN`,
`PluginLibrary` (dlopen, ABI record check, driver factory), `Host`, `DiscoveryContext` (USB devices from
`rfbench::transport` enumeration).
Verification:
- unit tests: value and schema construction; a test plugin module built in `sdk/device/tests/` is loaded, its driver created,
  and a module with a wrong `abi_version` (a second test module) is refused with a message naming the field;
- the header compiles alone (`CMAKE_VERIFY_INTERFACE_HEADER_SETS`);
- three presets pass; review against device_model.md, field by field.

### P1b — DeviceRunner

Scope: `DeviceRunner` per device_model.md §7: one thread, command queue, acquire loop started and stopped by a watch count,
busy state from `busy_until`, unresponsive report, exception wrapper, orderly close.
Verification:
- unit tests with a scripted fake `Device`: a write during acquire stops acquire, runs, and resumes it; commands queue while
  busy and the expected end is reported; a call past expected end + 10 s is reported unresponsive (test uses an injected
  clock); an exception becomes `device_error`; close during acquire returns;
- TSan clean; three presets pass.

### P2 — Simulated devices (`plugins/sim`)

Scope: a simulated spectrum analyzer with a long sweep (sweep time from span and RBW, minutes possible), two modes (analyzer,
generator) that change the schema, tagged parameters, a device trace mode and detector, a long cancellable action, and a
tone plus noise in its trace. Address `sim:analyzer`. Document `doc/plugins/sim.md`.
Verification: unit tests through `DeviceRunner`; frames carry provenance and the settings sequence; a mode change sends a new
schema; three presets pass.

### P3 — tinySA plugin (`plugins/tinysa`)

Scope: [doc/plugins/tinysa.md](plugins/tinysa.md) — discovery by USB identity, open into the analyzer mode with the output off,
the schema of the MVP function list in that document, `acquire` with `scan` and `busy_until`, recorded sessions, hardware tests.
Verification:
- unit tests on recordings: open, every MVP parameter written and read back, a scan delivered as a frame with provenance,
  busy during a long scan, a write after a scan;
- hardware tests on the bench, with time limits: discovery, open, sweeps with plausible levels (the antenna sees FM stations
  88–108 MHz), attenuation and RBW read back, a long scan reports busy, the generator never switched on;
- the schema table in tinySA.md matches the code; three presets pass.

### P4 — Server (`server`)

Scope: [protocol](protocol.md) over WebSocket (civetweb), static files of the web UI, device manager (plugin loading from the
build tree, discovery, open/close, one `DeviceRunner` per device), control token, watchers, latest-wins frame delivery;
command line `rfb devices` (discovery listing) and `rfb serve [--port N]`.
Verification:
- unit tests with the sim plugin and a test WebSocket client: hello, discover, open, watch receives schema, values and frames,
  write by the controller, write by a watcher refused, token released on disconnect, busy events, a slow client gets only the
  newest frame;
- `rfb devices` lists the sim device and, on the bench, the tinySA;
- three presets pass.

### P5 — Web UI (`webui`)

Scope: [web UI](webui.md): device list and discovery, device panel rendered from the schema (every parameter type, groups,
actions with prompts and progress, mode changes), live trace plot of every stream with axes and units, busy indicator with
the expected end, control token take/release, watcher mode.
Verification:
- unit tests of the schema-to-controls mapping;
- an end-to-end test (Playwright, headless Chromium) against `rfb serve` with the sim plugin: open, change span, see a new
  trace with the new axis, mode change re-renders the panel;
- manual check on the tinySA; screenshots in the step report;
- **M1**: the owner tests the tinySA in the web UI.

### P6 — Layer 2 basics (`measure`)

Decision gate before it starts: where layer 2 runs (server C++ or browser) and how measurements are presented. The owner
decides on a written proposal.
Scope: markers (peak, next peak, delta, N dB down), trace averaging in power, max/min hold with the sweep counter, provenance
shown with every trace.

### Later steps (planned after M1)

| Step | Scope |
| --- | --- |
| P7 | R&S FSH20 plugin: spectrum and network analyzer modes, markers and native measurements of the device, over LAN and USB |
| P8 | SoapySDR plugin and spectrum from IQ in layer 2 |
| P9 | LibreVNA plugin |
| P10 | process host `rfb-plugin-host` and the Tektronix RSA plugin |
| P11 | relay (`remote` plugin) |
| P12 | Windows build |
| Final | clang-format, cmake-format, cspell, clang-tidy over the whole tree; CI lint job |

## Reference material

`attic/v1/` holds the previous implementation. Its drivers (`attic/v1/plugins/`), recordings (`attic/v1/tests/data/`) and
device documentation (`attic/v1/doc/functional/instruments.md`) are reference for device facts and quirks only; no code is
built from there and nothing new may depend on it.
