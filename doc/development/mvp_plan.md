# RFBench — plan v3: the acquisition-layer MVP

Starting state: commit `d3a8c39`. From the earlier plans it takes what serves acquisition: the control epoch, the buffer
model, capability instances and the ABI rules. It defers the rest (§8).

## 0. Decisions

| # | Decision | Source |
| --- | --- | --- |
| D1 | **MVP = the acquisition layer**: the engine core, the drivers, the simulator and the tests. The goal is to know that we take every needed datum from every device, and that the abstraction lets you configure everything a device offers. | the owner |
| D2 | **The JSON-RPC/WS server and the GUI are frozen**: they stay in the repository but outside the build (`RFBENCH_SERVER=OFF`, no CI and no tests). They are not adapted to ABI changes. They return as the web API, a thin layer over the engine's C++ API. | the owner |
| D3 | **Removed**: `python/`, `relay/`, MCP (it was only in the documents) and the CLI commands `sweep`, `watch` and `capture`. `rfb serve` and `rfb token` freeze together with the server. Only `rfb devices` remains for diagnostics (K2). | the owner |
| D4 | **The API and the ABI change without constraints**: ABI revision 0 applies until the freeze, with no aliases, shims or compatibility promises. | the owner |
| D5 | **The session and connection model is not chosen.** Acquisition gives two things: shared acquisition state with a single change arbiter, and results distributed to many independent consumers. The arbiter is an interface. The MVP has one implementation, exclusive control as today, and other policies can be plugged in without changes to the acquisition (§2.5). | the owner |
| D6 | **Every component is developed in isolation**: its own CMake target, its own test program and fakes at the boundaries. Dependencies point only downwards (§1). | the owner |
| D7 | **Safety without weakening**: outputs switch off at session end, release, takeover, close and exit, and the engine enforces the level limit. The first step is fixing the takeover race (S0). | a project rule |
| D8 | **Tests as an MVP product**: unit per component, the simulator as the reference device, recordings, property tests, fuzzing, mutation tests and the hardware test matrix (§4, §5). | the owner |
| D9 | **Strata does the implementation** (Claude Code on this PC, local model) according to the protocol in §7. I prepare the tasks, verify and commit. | the owner |

## 1. Components

```mermaid
flowchart TB
  subgraph sdk["sdk/ (for the plugin author)"]
    H["rfbench_plugin_api: plugin.h"]
    DRV["rfbench_sdk: driver.hpp"]
    TR["rfbench_transport: serial, TCP, SCPI, process, record/replay"]
  end
  subgraph core["core/ (engine)"]
    DSP["rfbench_dsp: windows, FFT, detectors, segment plan (pure)"]
    HOST["rfbench_host: plugin loading, Instrument, capability adapters, the spectrum derived from IQ"]
    ACQ["rfbench_acquisition: InstrumentControl, ControlArbiter, SafetyPolicy, BufferPool, Result, Subscriber"]
    AN["rfbench_analysis: markers, measurements (development frozen)"]
  end
  PL["plugins/: sim, tinysa, librevna, soapysdr"]
  SRV["server/, gui/ (frozen, outside the build)"]
  DRV --> H
  DSP --> H
  PL --> DRV
  PL --> TR
  HOST --> H
  HOST --> DRV
  HOST --> DSP
  ACQ --> HOST
  AN --> HOST
  SRV -.-> ACQ
```

| Target | Responsible for | Depends on | Tested by |
| --- | --- | --- | --- |
| `rfbench_plugin_api` | the C contract | — | `plugin_layout`, `plugin_header` (C and C++) |
| `rfbench_sdk` | C++ helpers for a driver: concepts, `guard`, operation tables, `AbortGate` | `plugin_api` | `ut_sdk` with a minimal driver in the test |
| `rfbench_transport` | device I/O and recording/replaying of sessions | — | `ut_transport`, fuzzing of the parsers (§5) |
| `rfbench_dsp` | the spectrum from IQ as pure functions: the FFT powers, the segment plan, the trace detector | `plugin_api` | `ut_dsp` without plugins, property tests |
| `rfbench_host` | loading modules, validating descriptions, `Instrument` as the host side of the ABI, the capability adapters incl. the `IqSpectrum` derived from IQ | `plugin_api`, `sdk`, `dsp` | `ut_host` with test modules, including hostile ones |
| `rfbench_acquisition` | control threads, the epoch, the arbiter, safety, buffers, distributing results | `host` | `ut_acquisition` on a fake driver (`FakeInstrument`), TSan |
| `rfbench_analysis` | markers and measurements on results | `host` (the result types) | `ut_analysis` (the existing tests) |
| plugins | drivers | `sdk`, `transport` | `ut_<driver>` on recordings, `hw_<driver>` on hardware |

Rules:
- A plugin links nothing from `core/`.
- Every target has its own test program, runnable without the rest, and binds its dependencies with
  `target_link_libraries` at the right visibility.
- The CMake test `layering` checks the target graph (`cmake --graphviz`) and fails when a dependency points upwards.

## 2. The acquisition layer

### 2.1 Capability model

- An **Instrument** has a list of capability instances. An instance is `{class id, index, name}`, e.g. `iq.v1#0 "rx0"`,
  `iq.v1#1 "rx1"`, `signal_source.v1#0 "port1"`, `s_parameters.v1#0 "vna"`. Today every capability is single, so Lime's
  second antenna or LibreVNA's second port have no address.
- A **capability class** is a textual ID and a section in `plugin.h`: the settings, limits and result structures and an
  operations table. A new device class is a new ID and a new section; the loading and the acquisition mechanism do not
  change. Classes in the MVP: `spectrum.v1`, `iq.v1`, `signal_source.v1`, `device_settings.v1` and the new
  `s_parameters.v1` (LibreVNA, K4). The classes `waveform.v1` (oscilloscope) and `power_sensor.v1` (power sensor) get a
  header sketch and an implementation in the simulator only (S5), to prove that the ABI carries them before any hardware
  appears.
- **Configuring everything the device offers**:
  - Settings common to a class have typed fields in the class's structure (center, span, RBW, sample rate, level…), with
    a `fields` mask and the applied state (`applied`) always returned.
  - Device-specific settings are described by `device_settings.v1`: descriptors of name, type, unit, range, choices and
    flags. For every instance, not only for the instrument.
  - A role flag on the descriptor (`ACQUISITION`, `OUTPUT_SWITCH`, `OUTPUT_LEVEL`, `READ_ONLY`, `HOST_PATH`) tells the
    engine what a setting does to the acquisition and to safety, without per-device code.
- **The fairness rule**: the engine and a driver never silently change what the client asked for. Every rounding or
  refusal comes back in `applied` or in an error naming the field it concerns.

### 2.2 Results and buffers (the memory model)

| Stage | Mechanism | Copies |
| --- | --- | --- |
| driver ← host | the host takes a buffer from the `BufferPool` (the size from the capability's limits) and hands it to the driver as `RfbenchBuffer {data, capacity, stride}`; the driver writes in place | 0 |
| host → result | the buffer and the metadata close into an immutable `Result` (`std::shared_ptr<const Result>`, the deleter returns the memory to the pool) | 0 |
| result → consumers | every `Subscriber` gets a copy of the pointer, not of the data; views are `std::span<const T>`, a channel = a strided view | 0 |
| IQ → spectrum | `rfbench_dsp` reads blocks through views, and its output is a new `Result` from the pool | 1 (by nature: FFT) |
| consumption by the future web API | a binary frame with a header + an `asio::const_buffer` pointing at the result's data, which lives until the send finishes | 0 (designed, implemented in the web API phase) |

- Every result carries common metadata (`ResultHeader`): the capability instance, the settings generation, a timestamp
  with its source, flags (`GAP`, `OVERLOAD`, `UNCALIBRATED`…) and the unit.
- `BufferPool` is per instrument and has a limited byte budget. It has `try_acquire`; with no free buffer the producer
  does not wait, it applies the consumer's policy (§2.3). The pool lives as long as the last result from it (a
  `shared_ptr` to the pool state in the deleter).
- Sample formats in the ABI: `CF32`, `CI16`, `CI8`, `F32`, `I16`, `I8`, that is complex and real, with a scale and an
  offset for integers. Conversion to `float` happens only at a consumer that needs it.
- The decision of architecture review 2, accepted: the buffers stay **host-owned** (the table above). Two extensions have
  triggers: `grow_buffer` in `RfbenchHost` (the host allocates on the driver's word, for a result whose size is only
  known during the read — a SCPI driver reading a binary `#<n><len>` block, a scope whose record length the device picks,
  a segments-until-timeout mode), and **lending driver buffers** (with a loan limit and a copy fallback) only for an
  instrument at ≥ ~2 GB/s whose library returns holdable buffers in ≥ 4 slots. `ResultBlock {memory, size, release,
  context}` already carries a borrowed block, so a later lending changes the ABI and the adapter, not `Result` or
  `Subscriber`; a host pool in shared memory is also what keeps process isolation (`RFBENCH_DRIVER_ISOLATE`) zero-copy.

### 2.3 Threads

| Thread | How many | Does | Never |
| --- | --- | --- | --- |
| `control[i]` | 1 per instrument | every driver call except the parallel `read`; checks the epoch and safety before each call; steps long operations in slices | does not wait for a consumer |
| `aborter[i]` | 1 per instrument | repeats `abort` every 10 ms until the call returns (as today) | — |
| `stream[s]` | 1 per running stream under `CONCURRENT_READ` | `read` into pool buffers and publishes results | does not wait for a consumer |
| client threads | any | receive results from a `Subscriber` (`next(timeout)`) or through a callback on their own executor | — |

- **Publishing** (`Acquisition::publish`) puts the pointer into every subscriber's queue under its mutex and wakes it with
  a condition variable. There are no lock-free structures until a measurement justifies them.
- **Subscriber policies**:
  - `Latest`: a queue of capacity 1; a new result replaces the old one and the skipped counter grows.
  - `Lossless(n)`: a queue of n; on overflow the oldest result drops out, the next one gets the `GAP` flag and a counter.

  The producer never blocks, and data loss is never silent.
- **DSP processing (FFT)** in the MVP runs on the control or the stream thread that took the samples. A DSP pool is
  deferred; it returns when a measurement shows that control-task latency exceeds 100 ms at full throughput (§8).
- **Cancellation**:
  - `abort` through `AbortGate`;
  - close: the outputs off first, then stop the streams, then `close`;
  - the engine's exit closes the instruments in the reverse order of opening.

### 2.4 Safety

`SafetyPolicy` runs on the control thread only:
- it rejects a level request above the limit (also NaN and an unknown level when switching an output on);
- after applying settings it checks the `applied` state and switches the output off when it exceeds;
- it switches the outputs off at release, takeover, close, exit and mode switch.

The policy works generically, from field roles (§2.1), so it covers every class with an output, future ones too. A fixed
set of safety regression tests (`ut_safety`) is an acceptance criterion of every step.

### 2.5 Arbitration and the open session model

- `ControlArbiter` is an interface: `bool may_configure(ClientId, Instance, SettingsChange)`, `take(ClientId, force)`,
  `release(ClientId)` and the epoch. The MVP has `ExclusiveControl`: one owner per instrument, as today.
- A change to settings marked with the `ACQUISITION` role goes through the arbiter. Reading results and one's own
  analysis do not need it.
- This makes it possible to plug in later, without changes to the acquisition:
  - (a) sharing when the settings are identical: the arbiter refuses a change that differs from the shared state unless
    everyone agrees;
  - (b) time reservations;
  - (c) observers without the right to change.

  The choice belongs to the owner later.
- Every control task carries `(ClientId, epoch)`. A takeover raises the epoch, removes the old-epoch tasks from the queue
  and switches the outputs off first. A task with an old epoch ends `not_controller` before it touches the driver (S0).

### 2.6 The instrument lifecycle (a state model)

States:
- `Closed`;
- `Opening`;
- `Open` (idle);
- `Busy` (a sweep or a measurement in progress);
- `Streaming`;
- `Disconnected` (the device is gone; the handle lives);
- `Closing`.

The transition table is part of the code (`InstrumentLifecycle`), and every user call in every state has a defined
outcome: success, `WRONG_STATE`, `DISCONNECTED`, `BUSY` or `TIMEOUT`. Never a hang or an exception.

Scenarios that must be tested for every class and every driver:
- **Opening:**
  - opening a device that does not exist;
  - opening a device held by another process;
  - repeated open attempts, also parallel;
  - opening during `discover`.
- **Closing:**
  - `close` in every state, also during a sweep, a stream and an opening;
  - double `close`;
  - `close` after a disconnect.
- **Disconnection:**
  - a sudden disconnect during a sweep, a stream and a configuration;
  - calling every operation after a disconnect;
  - reopening after the device returns.
- **Races:**
  - `abort` against the operation finishing;
  - `abort` against `close`;
  - configuration during a stream;
  - closing the engine with open instruments.

Every scenario works first on the simulator with error injection (S5), then on hardware (S8). Disconnecting on hardware:
- USB devices: switch the port off with `uhubctl` if the hub supports it, or a manual procedure described in the test
  (`RFBENCH_MANUAL=1`);
- LibreSDR over IP: block the traffic.

The `Disconnected` state switches the outputs off on reconnect, before anything else reaches the device.

### 2.7 Configuration presets

A preset is a record of all the applied settings of an instrument: every capability instance, the typed fields and the
device settings. It saves as JSON with the device identity (maker, model, serial number) and the ABI revision.

Loading applies the settings in the order of dependencies (mode → range → the rest). The result shows what was accepted,
what was rounded and what was refused, field by field, never silently.

Outputs from a preset never switch on by themselves. A preset with an output on loads with the output off and with an
information about it.

Code: `rfbench_presets` (depends on `acquisition`). Saving and loading through the C++ API now, through the web API
later.

### 2.8 Calibration (the data model now, the procedures later)

Goal: the devices are to be trustworthy measuring instruments, so every result says in what calibration state it came
from.
- **Calibration data:** a record per device (serial number), the capability instance and the validity range:
  frequencies, settings (gain, sample rate), time and temperature if the device reports it. Stored in the user data
  directory.
- **Applying calibration:**
  - through a correction stage in `acquisition` (e.g. a level-versus-frequency table for an SDR);
  - through the driver when the device has its own (the VNA SOLT in LibreVNA).
- **The result header** always carries the state: `uncalibrated` / `relative` / `factory` / `user` (record id, age).
- **Procedures** (later, as control procedures, when the services return):
  - VNA calibration with LibreCAL;
  - SDR level calibration against the LibreVNA generator or a tinySA;
  - LO-leakage reduction and IQ-imbalance correction in an SDR: measuring the residual LO and the image, correcting with
    SoapySDR `setDCOffset` / `setIQBalance` or digitally, verified on a tinySA.

In the MVP only the data model, a flag in the result and a test that an uncalibrated result is marked so.

## 3. ABI (working revision 0)

- `RFBENCH_PLUGIN_ABI_REVISION` is exchanged in both directions (`RfbenchHost.revision`, `RfbenchPlugin.revision`). Until
  the freeze, the host refuses a module of another revision. After the freeze: appending only, and a producer emits no
  values or fields newer than the consumer's revision.
- Structures grow with `struct_size`. Arrays of structures that can grow are arrays of pointers, not a `T*` indexed by
  `sizeof`.
- Text is a `const char*` with an explicit lifetime (until the next call on this instance) or a buffer supplied by the
  host. `char text[128]` goes away.
- Time is `RfbenchTimestamp {int64_t ns; uint32_t fs; uint32_t source}`: nanoseconds UTC, femtoseconds of the fractional
  part for GS/s sampling, the time source.
- Capability instances: `capability_count`, `capability_info(i)` → `{id, index, name, flags}` and `capability_ops(i)`.
- An unknown enum value in a result: the host maps it to `UNKNOWN` and logs once. In a request: `UNSUPPORTED` naming the
  field it concerns.
- Buffers: `RfbenchBuffer {void *data; uint64_t capacity_bytes; uint32_t channels; uint32_t format; uint64_t
  channel_stride_bytes; double scale; double offset}`. The memory belongs to the host and the driver only writes.
- Every new and changed structure has a layout test (`plugin_layout.inc` in C and C++) and a size and alignment probe. No
  implicit padding.
- The extension point "from above": `RfbenchPlugin` will get an appended array of processors, but only when the
  measurement services return (§8). Now we reserve only the rule, no fields.

## 4. Devices and the test matrix

| Device | Capability in the MVP | What is missing today |
| --- | --- | --- |
| sim | all classes, driven by a scenario (S5) | scenarios, formats, many channels, error injection, `waveform` and `power_sensor`, `s_parameters` |
| tinySA Ultra | `spectrum`, `signal_source` (generator mode), `device_settings` | the full device-settings list; the generator on hardware only with a load on the port (an antenna today, so the output tests are off) |
| LibreVNA | `spectrum` (SA), `signal_source` (generator), `s_parameters` (VNA), `device_settings` | `s_parameters.v1` (K4), device settings |
| R&S FSH20 (LAN and USB) | `spectrum`, `s_parameters` (VNA, option K42) | `s_parameters.v1` |
| LimeSDR-USB | `iq` × 2 coherent channels, `signal_source` (TX), derived `spectrum` | two channels in one block (K5); TX only with an RF loopback over a cable |
| LibreSDR / Pluto (USB and IP) | `iq` (1 channel through SoapyPlutoSDR), `signal_source` (TX), derived `spectrum` | the full Soapy settings list; TX only with an RF loopback over a cable |

For every row and every capability instance the hardware tests check:
1. detection and identity;
2. the reported limits consistent with the manufacturer's documentation;
3. every setting: write, read `applied`, the range edges and a refusal out of range;
4. data correctness on a known signal (the LibreVNA generator → 3 dB → LibreSDR; FM stations on the antennas), with a
   tolerance given in the test;
5. throughput: the full sample rate for N s without `GAP`, or with an explicitly measured limit;
6. `abort` and close during an operation;
7. output safety: off after release, takeover and close, the level limit.

Every test has a time limit and prints the measured values. Generators drive only loads and attenuators on a cable and
never above the engine limit.

Tests without duplication:
- one case checks one behavior;
- variants are parameterized tests (`TEST_P`, scenario tables), not copies;
- shared fixtures and helpers in one place per component;
- the reviewer of each step rejects a test that repeats an existing one;
- S10 removes tests that kill no mutant beyond what others kill.

## 5. The test strategy

| Kind | Where | Tool | Criterion |
| --- | --- | --- | --- |
| unit | every target separately | GoogleTest, 3 presets (native-linux, -asan, -tsan) | 100 % pass |
| the reference device | `sim` driven by a scenario (JSON in the address or in a file) | — | every capability class has correct and failing scenarios |
| recordings | the serial and SCPI drivers | record/replay from `transport` | sessions recorded on hardware replay deterministically |
| properties | `dsp`, `acquisition` | random settings sequences on sim (the seed in the log) | invariants: `applied` within limits, the generation grows, outputs off after release, no buffer leaks |
| fuzzing | the tinySA and SCPI parsers, Soapy profiles, plugin description validation, the recording parsers, the sim address | libFuzzer with clang 21 in a separate `fuzz` preset (K6) | 10 min per target in the nightly CI, the corpus in `tests/fuzz/corpus/` |
| mutation | `acquisition`, `dsp`, `host` | mutant_strain (GCC + gcov; an early version of the tool) | the result saved as a baseline; surviving mutants analyzed and closed with tests (K7) |
| hardware | `tests/hardware/` | `RFBENCH_HARDWARE=1`, labels | the matrix from §4; the tests may use the measuring instruments freely (the owner's decision K4), within the rules below |

The hardware rules (device and legal protection):
- no receiver input gets more than −10 dBm;
- nothing transmits over the air: a generator output goes only into a cable with an attenuator or a load, and a port with
  an antenna does not transmit;
- outputs switched off at the end of every test, also on failure;
- serial ports identified through sysfs, and never the ST-Link, PlutoSDR console or LibreCAL ports.

## 6. Migration steps

Every step must meet the same conditions:
- the build and tests on 3 presets;
- `ut_safety` green;
- formatting, spelling and `layering` green;
- the documentation for agents updated in the same step;
- hardware tests where the step touches drivers.

| Step | Scope | Acceptance |
| --- | --- | --- |
| S0 | (after S1) The control epoch in `InstrumentControl` (the core, not the frozen server): tasks with `(ClientId, epoch)`, takeover and release remove the old-epoch tasks and switch the outputs off first, read-modify-write as one task | a deterministic race test of `settings.set` against a takeover, which fails before the fix and passes after it |
| S1 | Tidying up: removing `python/`, `relay/`, `rfb sweep/watch/capture`, MCP from the documents; the server, the GUI and `rfb serve/token` behind `RFBENCH_SERVER=OFF`; `rfb devices` as the only diagnostic command (K2); AGENTS.md, README and the roadmap describe the MVP | the build without the server; `rfb devices` lists the plugins, the refused modules and the devices; no reference to a removed part remains |
| S2 | The split into the targets of §1 (`sdk/`, `host`, `acquisition`, `dsp`, `analysis`) and the `layering` test; mechanical moves | every target builds and tests separately; the `layering` test detects a deliberately added upward dependency |
| S3 | ABI part 1: the revision, capability instances, text without arrays, `RfbenchTimestamp`, the enum rules; all drivers rewritten | layout tests and probes; all the unit and hardware tests so far pass |
| S4 | Buffers and results: `BufferPool`, `Result`, `Subscriber` (`Latest`, `Lossless`), `RfbenchBuffer` in the ABI, sample formats; zero copies from the driver to the consumer | a test that the data address at the consumer = the address in the driver's buffer; a pool-exhaustion test; TSan; no leaks in ASan |
| S5 | The scenario simulator: channels, formats, tone(s), noise, delay, gaps, errors (timeout, disconnect, a bad reply), outputs; the `waveform.v1` sketches (real samples, many channels, trigger, segments) and `power_sensor.v1` implemented in sim only | every class has correct and failing scenarios; property tests on sim |
| S5b | `InstrumentLifecycle`: the state model of §2.6 in `acquisition`, all scenarios on the simulator | the transition table in code; a test for every (state, call) pair; no call hangs longer than its time limit |
| S5x | The fixes of architecture review 2: the scenario parser as untrusted input (bounded file reads, duplicate setting and action names refused in the host, bounded lists), the IQ read granularity in the limits with zero-copy RSA reads, the `waveform.v1` corrections (uint64 counts, channel mask and position map, per-channel scale as the only scale, per-segment flags, checked sizes), `full_scale` per IQ channel, the settings generation in the source settings, the documents that disagreed with the code | the three presets pass; every refusal has its test; the RSA reads into the host buffer when it fits, the fallback tested too |
| S5c | The acquisition layer for every class: the watchdog and the `Hung` lifecycle state (a call that no abort ends detaches the control thread, close and exit do not wait for it), per-class controllers in `acquisition` (IQ, waveform and power get the pool, the arbiter, the epoch and the subscribers the spectrum has), `Result` metadata per class, the `RFBENCH_CAPABILITY_ACTIVE` flag honored (a mode that excludes a capability stops its sweeps at once), a common `RfbenchTrigger` in the ABI | the spectrum-free classes deliver through `InstrumentControl` on sim; a hung fake driver reaches `Hung` and the engine closes cleanly; the RSA in IQ mode idles its spectrum without per-second warnings |
| S5d | Field roles (`OUTPUT_LEVEL`, `OUTPUT_SWITCH` on typed fields and descriptors) and actions through the arbiter and the safety policy (an action that can switch an output goes the way a set does: epoch, applied check, outputs off) — moved from S8 | the safety regressions of `ut_safety` extended to actions and roles; an action cannot leave power on a connector |
| S6 | `s_parameters.v1` and the LibreVNA VNA mode (K4) | sim + recordings; on hardware S11/S21 with documented cabling and a stimulus ≤ −20 dBm |
| S7 | Many IQ channels: Lime 2 × RX coherently in one block (K5); Pluto 1 channel; the IQ block aggregation and the per-class pool budgets of review 2 §1.6 | on hardware: two channels, the same timestamp, throughput without `GAP` |
| S8 | Full coverage of every device's settings (`device_settings` per instance) and the complete set of hardware tests from the §4 matrix | a coverage table in `doc/functional/instruments.md`: every setting of every device has a test |
| S8b | The lifecycle scenarios on hardware (disconnect through `uhubctl` or manually, LibreSDR over IP by blocking the traffic) | every driver passes the scenarios of §2.6 |
| S8c | Presets (§2.7) and the calibration data model with a flag in the result (§2.8) | save → load replays `applied` bit for bit on sim and on every device; a report of refused fields; preset outputs off |
| S9 | Fuzzing (the `fuzz` preset, corpora) and extended property tests | 10 min per target without a crash; found bugs have regression tests |
| S10 | Mutation tests with mutant_strain on `acquisition`, `dsp` and `host`: the final verification of the test cases' worth | the report saved; surviving mutants closed with tests or justified; tests that kill no mutant removed or merged |

## 7. The work protocol with Strata

Every step is one task for Strata (Claude Code on this PC through `~/Dokumenty/claude-strata-remote.sh`, in the
repository, with access to the hardware).

1. It gets the task file: the step's scope, the acceptance criteria, the hardware safety rules, a list of lessons from its
   earlier mistakes (e.g. invented APIs, silent changes of user values) and the requirement to check every library
   function in the headers.
2. It implements, builds 3 presets, runs the tests and, when the step requires it, the hardware tests with a time limit.
3. It starts a new reviewer subagent (the same local model) with the step's criteria. It fixes the remarks and repeats
   until a review gives > 95/100; at most 3 rounds, then it reports what is left.
4. It hands in a report: the changed files, the test results (counts), the hardware results, the review score.
5. I review the diff, run the presets and the hardware tests myself, and reject or commit.

Strata does not commit. One task at a time (the server has one slot).

## 8. Deferred (with a trigger and an extension point)

| Element | Returns when | The extension point that already exists |
| --- | --- | --- |
| the web API (from the frozen server) | the acquisition passes S8 | the C++ API `acquisition`, `Result` with a zero copy into frames |
| the GUI beyond the minimum | the web API works | the same API, setting descriptors for forms |
| the session model (sharing, reservations, observers) | the owner's decision | the `ControlArbiter` interface, the `ACQUISITION` role in the descriptors |
| services: traces, math, markers, export, control measurements | the web API works | `Subscriber` as the input, `analysis` as a library |
| processors from plugins | the first measurement outside the engine | appending an array to `RfbenchPlugin` |
| plots from many devices | the GUI beyond the minimum | every result carries axes and units |
| a federation of servers | the web API works | a remote instrument as a driver-client of the web API |
| a DSP pool | control-task latency > 100 ms at full throughput | `rfbench_dsp` is pure functions |
| SIMD FFTs and a GPU backend (Vulkan compute, the [roadmap's D9](../roadmap.md#open-decisions)) | a measured heavy stage on the CPU | `rfbench_dsp` is pure functions, the CPU is the reference |
| the `stream[s]` thread reading into pool buffers (§2.3) | multi-channel IQ (S7) | `RFBENCH_INSTRUMENT_CONCURRENT_READ`, `Iq::read` into the `BufferPool`, `Subscriber` |
| the ABI freeze (revision 1) | the first plugin author outside the repository | the revision exchanged in both directions |
| LibreCAL (VNA calibration) | after S6 | `device_settings` + `s_parameters` |
| raising the GCC minimum | the clang tools handle reflection, or a step needs a library from GCC 15+ | — |

## 9. The owner's decisions (accepted 2026-12-06)

| # | Question | Recommendation |
| --- | --- | --- |
| K1 | The server, the GUI and `rfb serve/token` entirely outside the build | accepted |
| K2 | Keep `rfb devices` (plugins, refused modules, discovered devices; no measurements) | accepted |
| K3 | The compiler minimum | GCC 14 stays |
| K4 | May the hardware tests run LibreVNA VNA sweeps (port 1 → 3 dB → LibreSDR RX1A, stimulus ≤ −20 dBm) | accepted: the tests may use the measuring instruments freely, within the hardware rules of §5 |
| K5 | Lime: two RX channels as one instrument with an `iq` capability of 2 channels in one block | accepted |
| K6 | Fuzzing compiled with clang 21 (libFuzzer), only in the `fuzz` preset | accepted |
| K7 | mutant_strain as a one-off study after S9 (the tool is in an early phase and rebuilds the project for every mutant) | accepted: only for the final verification of the test cases' worth and for removing duplicates |
| K8 | `rfbench_analysis` (markers, measurements) stays as a library with tests, without development | accepted |
