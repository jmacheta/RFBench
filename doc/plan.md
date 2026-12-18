# Plan

Each step delivers one component or one part of it, ends with a commit, and passes its verification before the next step that
depends on it starts. Steps without a dependency between them may run in parallel. How a step is worked on:
[working on a step](development/working_on_a_step.md).

**Milestone M1** (after P5c): the owner opens the web UI, controls the tinySA and sees its live trace.

The reviewer (Claude) reviews every step against its documents and verification, then commits it: one commit per step,
message `P<n>: <what the step delivers>`, body with the verification results.

**Status.** Each step starts with a checkbox line. When a step is committed the reviewer ticks it and adds the commits and a
one-line summary of what was built and what deviated from the documents. A deviation is allowed only when it fixes a real
problem; the reviewer checks its effect on later steps before the next step starts. A change of the architecture goes through
review rounds with a separate agent until the change plan scores at least 95/100, then the documents are updated.

## Dependencies

```
P1a ─ P1b ─┬─ P2 (sim) ───┬─ P3b ─ P4a1 ─ P4a2 ─ P4b ─ P4c ─ P5a ─ P5b ─ P5c ═ M1 ─ P6 (layer 2) ─ ...
           └─ P3 (tinySA) ┘
```

P3 needs only P1b. P3b fixes both plugins before the server work starts. M1 needs P5c.

## Steps

### P1a — Device SDK: types, interfaces, plugin modules

- [x] Done: 4595149. `sdk/device`: types, interfaces, `parse_address`, `to_device_error`, `PluginLibrary`,
  `rfbench_add_plugin`; 13 tests, one extra (incomplete addresses). No deviations.

Scope: `sdk/device` headers `device.hpp` and `plugin.hpp`: every type and interface of [device model](device_model.md)
§1–§7, §9 and §10 (`parse_address`, `to_device_error`, `abi_version`, `RFBENCH_PLUGIN`, `PluginRecord`, `PluginLibrary`,
`Host`, `DiscoveryContext`, `Found`); `cmake/rfbench_plugin.cmake` with `rfbench_add_plugin`
([server internals](server.md#files-at-run-time)); in the root `CMakeLists.txt`: `include(cmake/rfbench_plugin.cmake)`,
`CMAKE_RUNTIME_OUTPUT_DIRECTORY`, `add_subdirectory` of `sdk/device` (through `sdk/CMakeLists.txt`).
Verification:
- unit tests (`rfbench_ut_device`): `AValueHoldsEachAlternative`, `ParseAddressSplitsPluginLocatorAndOptions`,
  `ParseAddressDecodesPercentEncoding`, `ParseAddressRejectsAnAddressWithoutPlugin`, `TransportStatusesMapToCodes`,
  `ALibraryLoadsATestModuleAndCreatesItsDriver`, `ALibraryRefusesAModuleWithAnotherAbiVersion` (the message names the field
  and both values); the two test modules are built in `sdk/device/tests/` with `OUTPUT_DIRECTORY`;
- every public header compiles alone (`CMAKE_VERIFY_INTERFACE_HEADER_SETS`);
- three presets pass; review against device_model.md, field by field.

### P1b — DeviceRunner

- [x] Done: dcc4164, 2d2fe1e. `clock.hpp`, `runner.hpp`: `DeviceRunner` on two `std::jthread`s; `rfbench_ut_runner`
  with `tests/fake_device.hpp`, 20 tests, three extra (failed start, disconnected acquire, idle return). No deviations.

Scope: `clock.hpp` and `runner.hpp`: `Clock`, `SteadyClock`, `ManualClock`, `DeviceRunner`, `RunnerEvents` per
[device model](device_model.md) §8.
Verification:
- unit tests with a scripted fake `Device` and a `ManualClock`: `ARunnerEmitsTheSchemaOnStart`,
  `AWriteDuringAcquirePausesItAndEmitsValuesBeforeDone`, `CommandsQueueWhileBusyAndBusyCarriesTheExpectedEnd`,
  `ACallPastItsExpectedEndIsReportedUnresponsiveOnce`, `AnUnresponsiveCallThatReturnsIsReportedResponsive`,
  `AnExceptionBecomesADeviceError`, `CloseDuringADeafAcquireReturnsWithin200Ms`, `AcquireErrorsBackOffFromOneToTenSeconds`,
  `ASchemaChangeRereadsSchemaAndValues`, `TheLastUnwatchRequestsIdle`, `FramesAreNumberedPerStream`,
  `ProgressEveryTenSecondsIsNeverUnresponsive`, `BusyUntilMaxIsNeverUnresponsive`, `CancelOfTheRunningActionRequestsCancel`,
  `CancelOfAQueuedActionCompletesItAsCancelled` (`done` runs on the runner thread), `AnUnwatchDuringAPauseStillRequestsIdle`, `AnEventHandlerMayCallTheRunner` (no deadlock);
- TSan clean; three presets pass.

### P2 — Simulated devices (`plugins/sim`)

- [x] Done: 415cdb6, 452b9c4. `plugins/sim`: static library `rfbench_sim`, module `plugin.cpp`, `sim:analyzer` in three
  modes; 27 tests in suite `Sim`, 12 extra. Deviations: the runner no longer logs an acquire error after `close()`
  (§4.1 asks for `Error{cancelled}` there); plugin_guide.md now describes the static library layout.

Scope: [plugin guide](plugin_guide.md), [doc/plugins/sim.md](plugins/sim.md); creates `plugins/CMakeLists.txt` and adds `add_subdirectory(plugins)` to the root
`CMakeLists.txt` (P3 adds `tinysa` to the same files if it finishes first).
Verification: the tests named in sim.md, through `DeviceRunner` with a `ManualClock`; three presets pass.

### P3 — tinySA plugin (`plugins/tinysa`)

- [x] Done: a04899f. `plugins/tinysa`: static library `rfbench_tinysa`, module `plugin.cpp`, discovery by sysfs; 23 unit
  tests in suite `TinySa` on 5 recordings, 8 hardware tests in `TinySaHardware` (7 of the plan plus
  `ATinySaScansOnceWhenArmed`, the recording of the armed-scan unit test). tinysa.md gains the `sweeptime` and `status`
  replies and the display window. Deviations: the FM hardware test writes all 13 parameters so that one recording serves
  every write test; the hardware tests use two `gtest_discover_tests` calls for `hw_long`; the plugin rereads the window after a failed edge command and a change that `read` finds moves the settings sequence (§6.1); tinysa.md §5 describes the quiet lines of the busy test.

Scope: [plugin guide](plugin_guide.md), [hardware bench](development/hardware_bench.md),
[doc/plugins/tinysa.md](plugins/tinysa.md) (adds `tinysa` to `plugins/CMakeLists.txt`, creating it as P2 describes if
P2 has not): discovery by USB identity, open (§2b), the rows marked P3, `acquire` with
`scan`, the pending scan, recorded sessions, hardware tests.
Verification:
- unit tests on recordings (`rfbench_ut_tinysa`): `ATinySaIsDiscoveredByUsbIdAndProduct`, `ATinySaOpensIntoTheAnalyzer`,
  `ATinySaWritesAndReadsBack<Parameter>` for every P3 parameter, `ATinySaScanBecomesAFrameWithProvenanceAndSequence`,
  `ATinySaLongScanReportsBusy`, `ATinySaWriteDuringAScanWaitsForItsEndAndDropsThePendingFrame`,
  `ATinySaReadDuringAScanKeepsItsFrameForTheNextAcquire`, `ATinySaStoppedScansOnlyWhenArmed`,
  `ATinySaShortScanAfterALongOneClearsBusy`;
- hardware tests (`rfbench_hw_tinysa`), each with a time limit: discovery, open, sweeps with plausible levels (FM stations
  88–108 MHz), attenuation and RBW read back, a scan longer than 10 s reports busy, close during a 30 s scan returns within
  200 ms and the next open waits for the scan's end, the teardown reopen succeeds; one test runs the device through a
  `DeviceRunner` with a `SteadyClock` for 60 s (watch, a write during a scan, `continuous` off for 45 s) and sees frames, the
  write's values and no `unresponsive` event;
- the schema table in tinysa.md matches the code; three presets pass.

### P3b — Plugin fixes before the server

- [x] Done: fc0d054. tinySA estimate from `sweeptime`, configured addresses (first wins on one port), window rule in
  tinySA and sim; 5 new or changed unit tests, 114 tests in all. Deviations: `open` and the `in_use` check resolve symlinks
  like discovery, so a configured symlink address can be opened.

Scope: [doc/plugins/tinysa.md](plugins/tinysa.md) and [doc/plugins/sim.md](plugins/sim.md) as changed for P3b: the tinySA
scan estimate from the device's `sweeptime`, configured `tinysa:` addresses in discovery, the window rule (start below stop)
in both plugins.
Verification:
- unit tests: `ATinySaLongScanReportsBusy` (the first `busy_until` is the new estimate), `ATinySaScanPastItsEstimateExtendsBusy`
  (a copy of the FM recording with quiet lines past the estimate), `ATinySaWindowWithStartAboveStopIsRejected`,
  `ATinySaListsAConfiguredAddressByItsSysfsIdentity`, `ASimWindowWithStartAboveStopIsRejected`;
- the tinySA hardware suite passes; three presets pass.

### P4a1 — JSON codec and frame encoder

- [x] Done: 8ecd5e5. `rfbench/device/json.hpp` and `json.cpp` in `rfbench_device` (nlohmann_json PUBLIC);
  `rfbench_ut_codec`, 18 tests in suite `Codec` (fixes in 31fefb5). No deviations.

Scope: the codec and frame encoder of [device model §11](device_model.md#11-serialization) in `sdk/device`, as
[the protocol](protocol.md) encodes the model types and binary frames.
Verification:
- codec tests: `EveryValueAlternativeRoundTrips` (int64 stays int64), `ASchemaWithEveryFieldRoundTrips`,
  `ATwoChannelFrameEncodesByteForByte` (header length, padding, floats), `NumbersWithoutTypeDecodeByTheirForm`;
- three presets pass.

### P4a2 — Server core (`server`, no network)

- [x] Done: 31fefb5. `rfbench_server` (`DeviceManager`, `SendQueue`), `rfbench_ut_server`, 22 tests in suite `Server`.
  Deviations: `SendQueue::wants` and `set_streams(..., only_new)` added to the API (server.md updated); unknown plugin
  answers `invalid_argument`, `hello` with another protocol `unsupported`, cancel of an unknown id `bad_request`.

Scope: [protocol](protocol.md), [sim](plugins/sim.md) (options and actions the tests use); the
[core API](server.md#core-api-p4a2) of the server: plugin loading from directories, discovery, open/close on the worker
pool, one `DeviceRunner` per device, control holders, watcher sets, the per-device cache, send queues, dispatch of every
protocol method; adds `add_subdirectory(server)` to the root `CMakeLists.txt` (after `plugins`).
Verification:
- server tests (`rfbench_ut_server`) with the sim module on real time (`sim:analyzer?speed=1000`): `HelloMustComeFirst`,
  `DiscoverListsTheSimAnalyzer`, `OpeningAnOpenAddressReturnsItsId`, `WatchSendsTheSchemaAndAllValues`,
  `TheControllerWritesAndGetsValuesBeforeTheResponse`, `AWatcherCannotWrite`, `AWatchersReadIsAnsweredFromTheCache`,
  `ControlIsReleasedOnDisconnect`, `ASlowClientGetsOnlyTheNewestFrameAndEveryTextMessage`,
  `QueuedValuesAreMergedPerId`, `AWatchDuringALongSweepGetsTheBusyState`, `AResponseForADisconnectedClientIsDropped`,
  `ADeviceThatDisconnectsIsRemoved` (`disconnect_after=3`), `ARefreshUpdatesTheCacheAndOtherWatchers`,
  `ClosingADeviceSendsClosedOnceAndRemovesIt`, `DestroyingTheManagerWithOpenDevicesReturns`,
  `AnOpenThatFailsAtStartAnswersWithTheError` (`fail_open=1`), `ARunReportsProgressAndDoneToItsClientOnly` (`self_test`),
  `CancelEndsARunningOperationAsCancelled`, `TakeControlWhenHeldFailsWithBusyNamingTheHolder`;
- TSan clean; three presets pass.

### P4b — Protocol over WebSocket

- [x] Done: 718166a. `HttpServer::start` (returns `Result`, a bind failure is `io_error`), `/ws`, static files without
  directory listing; `rfbench_ut_http`, 7 tests in suite `Http`. Deviations: `CMAKE_POLICY_VERSION_MINIMUM` 3.5 around
  civetweb's package (CMake 4); three TSan suppressions for civetweb's stop races (server.md#civetweb).

Scope: [server internals](server.md), [protocol](protocol.md): civetweb in `cmake/requirements.cmake`, `HttpServer` with the
WebSocket endpoint `/ws` on the core API, static files.
Verification: tests with civetweb's WebSocket client: `AWebSocketClientCompletesHello`, `EveryMethodAnswersOverWebSocket`,
`AFrameArrivesAsOneBinaryMessage`, `StaticFilesAreServed`; three presets pass.

### P4c — Command line

- [x] Done: c2ddb1f. `rfb devices`, `rfb serve` (`server/src/main.cpp`); 3 tests in suite `Rfb`. Deviations: civetweb
  built with `SOCKET_TIMEOUT_QUANTUM=100` so `serve` ends within 2 s of SIGINT (2 s by default); `ut_rfb.cpp` and
  `ut_http.cpp` share `http_get` in `server/tests/ws_client.hpp`. On the bench `rfb devices` lists the tinySA, RSA507A,
  FSH20 and sim.

Scope: `rfb devices`, `rfb serve` with the options of [server internals](server.md#command-line), shutdown on SIGINT.
Verification: tests in `rfbench_ut_server`, with `<rfb>` = `$<TARGET_FILE:rfb>` passed as a compile definition:
`RfbDevicesListsTheSimDevice` runs `<rfb> devices --plugins <dir of rfbench_plugin_sim>` with `popen` and finds a line
starting `sim:analyzer`; `RfbServeAnswersHelloAndServesTheWebUi` and `RfbServeEndsWithin2SecondsOnSigint` start
`<rfb> serve --port 18081 --webui <temporary dir with index.html>` with `posix_spawn`, keeping its pid, retry a civetweb
WebSocket connect for up to 5 s, and end it with `kill(pid, SIGINT)` and `waitpid(pid, …, WNOHANG)` polled for at most 2 s
(SIGKILL in the fixture's teardown if it still runs); three presets pass.

### Stack gate

- [x] Done: 2026-12-09. The owner chose Svelte 5 + TypeScript + Vite + uPlot; webui.md records it.

### P5a — Web UI skeleton

- [x] Done: 0ca64e2. `webui/` (Svelte 5 + TS + Vite), `protocol.ts`, Devices and Device screens; CTest
  `rfbench_webui_unit` (Vitest) and `rfbench_webui_e2e` (Playwright on `sim:analyzer`). Deviations: `find_program(npm
  NAMES npm)` (the one-argument form is a CMake error); CTest also passes `RFBENCH_WEBUI_DIR` to Playwright; tests in
  `webui/src/lib/` and `webui/e2e/`, not `webui/test/`.

Scope: [protocol](protocol.md); build integration of [web UI](webui.md#build) (`add_subdirectory(webui)` in the root `CMakeLists.txt`, `RFBENCH_WEBUI` `OFF` in the asan and tsan presets of
`CMakePresets.json`), protocol client in TypeScript, Devices screen (discover, open), Device
screen showing values as a plain list, Refresh.
Verification: Vitest for the protocol client (encode, decode frames); Playwright: open `sim:analyzer`, see its values.

### P5h — Hardware tests without special cabling

- [x] Done: 0b57660. Bench runs (RSA not attached): without level-2 variables 7 pass, 21 skip; with them 18 pass
  (tinySA 8, FSH 10), 10 RSA skip as not found. Deviations: tinysa.md gained a hardware test table; the rsa.md and fsh.md §5
  bullets now say a missing instrument skips. The RSA `FAIL()` on a loopback setup under 20 dB ran on hardware 2026-12-18
  (`rsa_loopback_5db`); `RFBENCH_RSA_LOOPBACK_DB` became `RFBENCH_RF_SETUP` in P5h2.

Scope: the hardware tests of `tinysa`, `rsa` and `fsh` in two levels.
- Level 1 needs only the instrument attached; a test whose instrument is not found skips with a message naming it, instead of
  failing.
- Level 2 needs a signal path that the environment describes, and skips without it:
  - `RFBENCH_TINYSA_ANTENNA=1` (an antenna on the RF port) for `ATinySaSweepsTheFmBand`;
  - `RFBENCH_RSA_LOOPBACK_DB=<dB>` (tracking generator through that attenuation into the input) for
    `ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel`. It refuses a value below 20 dB and expects the peak at the
    generator level minus that attenuation.
  - The FSH has no level-2 test until P7b (`RFBENCH_FSH_LOOPBACK_DB`).
- hardware_bench.md "Running" and the test tables of the three plugin documents name each test's level.

Verification: with `RFBENCH_HARDWARE=1` and no level-2 variable, the two level-2 tests skip and the others run; with the
variables set as on this bench (30 dB, antenna), all pass. A hardware test whose instrument is absent skips. Three presets
pass.

### P5b — Device panel

- [x] Done: 6f9d5ef. `panel.ts` (schema → panel model), `Panel.svelte`, `Parameter.svelte`; Vitest
  `panel.test.ts`, Playwright `panel.spec.ts` (5 tests). Deviations: a number with `allowed` is a field plus a select of
  the allowed values (the sim coerces typed values); the first watch uses default streams and the schema handler re-watches
  with `none`. The prompt dialog is covered by Vitest only (no sim action has a prompt).

Scope: the panel rendered from the schema: every parameter type of webui.md, groups, auto switches, actions with prompts and
progress, outcomes, mode changes, control take/release, read-only watcher mode.
Verification: Vitest of the schema-to-controls mapping; Playwright: change RBW and see the coerced value, run `self_test` and
cancel it, mode change re-renders the panel, a second browser context sees changes and cannot write.

### P5c — Plots and busy state

- [x] Done: 79fc02f. `plot.ts`, `Plot.svelte`, Vitest `plot.test.ts`, Playwright `plot.spec.ts`; manual script
  `webui/e2e/manual/tinysa.ts` (tinySA: FM band 90–110 MHz shows stations). Deviations: Playwright `workers: 1` (the specs
  share the one sim device and control is exclusive); the busy line sits above panel and plots. M1 waits for the owner.

Scope: one uPlot per stream with units and provenance, greyed frames older than the last write, busy countdown.
Verification: Playwright: change span and see a trace with the new axis; a long sim sweep shows the countdown;
`rfb devices` lists the tinySA on the bench; manual check on the tinySA with screenshots in the step report; **M1**: the owner tests the tinySA in the web UI.

### P5d — Command line and logging

- [x] Done: ad7c954. argparse `rfb` with `--help` per subcommand, spdlog (`--log-level`, `--log-file`), statistics
  every 10 s, `transport::traced` in the tinySA and FSH plugins. Deviations: `RunnerEvents::acquire_started()` for the
  acquire time; `--plugins` stays repeatable; defaults in the help text (argparse `default_value` hides the metavar);
  `trace` lines stay in the server log (not sent as `device.log`). Bench (FSH, trace): 1.0 frames/s, acquire 1050 ms, of
  which `INIT` to the first `*ESR?` answer 511 ms and `TRAC:DATA?` (ASCII) 160–250 ms.

Owner feedback after P5c (2026-12-10): the command line has no help, and the terminal shows nothing that helps verify the
server. Scope:
- `rfb` parses its command line with p-ranav/argparse (CPM, pinned): subcommands `devices` and `serve`, `--help` on each with
  a description, every option's meaning and default, `--version`.
- Logging with spdlog (CPM, pinned, `std::format` backend): coloured lines on stderr, `--log-level trace|debug|info|warning|error`
  (default `info`), `--log-file <path>` (no colours). One logger per plugin (its `Host::log` lines) and one for the server.
- `info`: start (address, web UI directory, plugins), clients connecting and leaving, device open/close/control/closed with
  reason, errors and warnings. `debug`: every request with its method and outcome, writes with their results. `trace`: the
  traffic to each device (see below).
- Frame statistics: every 10 s per device with watchers, at `info`: frames/s, mean and maximum interval between frames, mean
  `acquire` time.
- Device traffic: `Level` gains `trace`; `Host` tells a plugin the lowest level it wants; `transport::traced(stream, sink)`
  wraps a `Stream` like `record` and reports each write and read (text as text, binary as length + first bytes, at most 200
  characters) with the time since the previous write. The tinySA and FSH plugins wrap their stream when the host wants
  `trace`; the RSA logs its vendor calls at `trace` in P10b.
Verification: unit tests of the command line (help text lists every option, unknown option fails with a message), of `traced`,
and of the statistics; manual run on the bench with `--log-level trace` in the step report.

### P5e — Refresh rate of the FSH and the tinySA

- [x] Done: c9a38d1. FSH 7.8–8.1 frames/s at sweep time 0.02 s (was ~1); tinySA one frame per 484 ms at 88–108 MHz,
  450 points, 0.2 s (was 630 ms; a bare `scanraw` takes ~0.5 s). Hardware: FSH 11/11, tinySA 9/9; unit 272/272, asan and
  tsan pass. Deviations: the FSH answers the empty block `#10` for 0.3–0.7 s after `INIT:CONT ON` or a write, and the
  plugin asks again within the 5 s reply limit (fsh.md §2d); the runner's read of every value at the first watch stays (an
  SDK behaviour for every plugin, once per watch, not per frame); the document review loop ended at 93/100.

Measured 2026-12-10 through `rfb serve`: sim ~20 frames/s; FSH at sweep time 0.02 s one frame per 1.23 s (a single
`INIT;*OPC` takes ~1 s on the FSH itself, each query ~40–100 ms over the VPN); tinySA at 0.2 s one frame per 0.67 s. Measured
on the tinySA directly (90–110 MHz, 450 points, RBW 100 kHz, sweep time 0.2 s; frequencies as integers, the firmware reads
`90e6` as 90): `scan` 0.55–0.86 s, `scanraw` 0.60 s, so the tinySA's own sweep is the limit there; `scanraw` levels are
`uint16 / 32 − 174` dBm and equal `scan`'s. Continuous FSH mode with `TRAC:DATA?` gave ~3.5 new traces/s, `FORM
REAL,32` reads 18/s. The owner chose continuous mode for the FSH. Scope:
- FSH: in `continuous` true the FSH sweeps with `INIT:CONT ON` and `acquire` reads `TRAC:DATA? TRACE1` in `REAL,32`; after a
  write the first frame is read only after one sweep time plus margin, so it carries the new settings sequence;
  `single_sweep` and `continuous` false keep `INIT;*OPC`. fsh.md §2d is updated first (doc step, review loop).
- tinySA: frames from `scanraw` (binary, 3 bytes per point: `x` + uint16 LE, between `{` and `}`; only the documented
  three-argument form), and no command per scan that does not change anything; target: the frame interval within 10 % of
  the device's own `scanraw` time at the same settings. tinysa.md first.
- Every plugin (tinySA, FSH, RSA, sim): an audit of the commands per `acquire`, `write` and `read` from P5d's `trace` log;
  each command that a frame does not need goes, queries that can be combined are combined (one SCPI line, one round trip),
  binary transfer wherever the instrument offers it, no read-back of a value the plugin already knows. The step report has
  a table per plugin: commands and round trips per frame and per write, before and after.
- tinySA open: input left over from an earlier session's scan is drained before `version` (the owner saw "unknown model,
  version answered '-1.07e+02 0.0'", reproduced).
Verification: hardware tests measure frames/s through a `DeviceRunner` and assert the targets (FSH ≥ 2 frames/s at sweep time
0.02 s, tinySA within 10 % of its own `scanraw` time); a unit test of the drain at open.

### P5f — Value input and frequency edges

- [x] Done: 299b56d. `parseQuantity`/`formatQuantity` (prefixes, exponents, `m` = mega in Hz); edge coercion in sim,
  tinySA, FSH, RSA; `spectrum.display_range` tag; tinySA `ref_level`/`display.range` from `trace`, FSH `display.range`,
  RSA/sim plugin-side; fixed level axis with Autoscale. Unit 285/285, asan/tsan pass; hardware tinySA 11/11, FSH 14/14.
  Deviations: the tinySA scale rounds up to {0.5, 1, 2, 5, 10, 20} dB/div, so a range of 80 dB reads back 100; the FSH
  also answers short trace blocks while the trace fills, re-asked like the empty one. The reopen bug was not seen again.

Owner feedback after P5c. Scope:
- Number fields accept SI prefixes: `p n u µ m k M G T`; in a field whose unit is `Hz`, `m` and `M` both mean mega (the
  owner's choice); in other units `m` is milli. Values are shown with a prefix (`100 MHz`, not `100000000`).
- Analyzers: a `sweep.start` above `sweep.stop` (or the reverse) is `coerced`, not `rejected`: the written edge wins and the
  other edge moves to it (the minimum span). In the sim, tinySA, FSH and RSA plugins; device_model.md states the rule.
- The plot's level axis matches the instrument's display (owner, 2026-12-10: the tinySA plot autoscales and differs from its
  screen). Analyzers with a display expose `ref_level` (the top) and `display.range` (dB from top to bottom, from the
  instrument's dB/div × divisions), tagged `spectrum.ref_level` and `spectrum.display_range`: the tinySA gains both
  (`trace reflevel`, `trace scale`; read back from the device), the FSH gains `display.range` (`DISP:TRAC:Y`). The plot's y
  axis is `ref_level − range … ref_level` and follows changes made on the instrument (status polling). Devices without a
  display (RSA, sim, SDR) keep these as plugin-side values with the same ids, so the axis behaves the same everywhere; an
  "Autoscale" switch on the plot overrides it in the UI only. plugin docs and device_model.md (the tags) first.
- The owner saw no spectrum after FSH → back to the list → tinySA → back → FSH; not reproduced (protocol and Playwright,
  sim and bench). With P5d's logs the owner repeats it; the step fixes it if it shows up.
Verification: Vitest of the prefix parser and formatter; unit tests of the edge coercion per plugin.

### P5i — SDR plugin (SoapySDR), LimeSDR first

- [x] Done: 0982e6e. 18 unit and 7 hardware tests. Measured: 50 MS/s CF32 (400 MB/s) sustained, 61.44 MS/s not; CS16
  converted in the plugin reaches 25 MS/s, so CF32 is kept. Deviations: streams are set up with `skipCal=true` (SoapyLMS7
  would otherwise run a calibration that uses the chip's TX loopback); gaps come from timestamp jumps because SoapyLMS7 never
  reports an overflow from `readStream`; the trace is bounded to 30 frames/s; the sample-rate write does not rebuild the stream
  (SoapyLMS7 restarts it itself).

The owner's choice (2026-12-10): the LimeSDR-USB on the bench (USB 3.0, `1d50:6108`) is the source of large IQ streams for
P5g while the RSA is unavailable. Installed: SoapySDR 0.8.1 with `soapysdr0.8-module-lms7` (LimeSuite 23.11).
Scope:
- doc/plugins/soapy.md first (doc step, review loop): a `soapy` plugin over the SoapySDR C++ API, so the LimeSDR and later
  other SDRs share one plugin; addresses `soapy:driver=lime,serial=<serial>`; discovery enumerates only the drivers in a
  list (default `lime`) so no other module probes the bench; schema: center frequency, sample rate (the device's ranges),
  bandwidth, gain (overall and per element), antenna, channel; an `iq` stream of complex float32 blocks (`CF32`) and a
  `trace` stream (FFT magnitude in dB, window and size as parameters) computed in the plugin.
- Receive only. Transmit is not in this step; any later TX test follows the SDR rule of hardware_bench.md
  (`RFBENCH_RF_LOOPBACK=1`).
- `readStream` into buffers the plugin reuses; blocks delivered without a copy where the Device model allows it; overflow
  (`SOAPY_SDR_OVERFLOW`) reported as a `gap` on the next block.
- Hardware tests (level 1, the LimeSDR attached): discovery, open, every setting read back, 10 s of `iq` at 10 MS/s and at
  the highest rate the USB link sustains without overflow (measured and reported), close within 200 ms.
Verification: unit tests on a fake of the Soapy device interface; the hardware tests; the measured maximum rate in the step
report.

### P5j — Web UI responsiveness under a fast stream

- [x] Done: 52992df. Measured: the ~2 s clicks were the pre-P5i-r1 4900 trace frames/s and are gone; every request
  waited ~42 ms for a delayed ACK (civetweb Nagle on), now 0.4–1.4 ms; a click shows its value in 59–97 ms with the LimeSDR
  at 2 and 50 MS/s. Deviation: unwatched `iq` blocks are still produced (~41% of one core at 50 MS/s); P5g owns that cost.

The owner's report (2026-12-11): with the LimeSDR open every click takes ~2 s and the plot is much slower than in typical
SDR applications. Exploration first: measure where the time goes on the path plugin → runner → server encoder → WebSocket →
browser decode → plot (frames/s and latency at each stage, the browser's main-thread time per frame from a Playwright
performance trace), with the LimeSDR at 2 MS/s and at its highest sustained rate, then fix what the numbers show. Targets: a
click's write shows its result within 200 ms; the plot redraws at the display's rate (at most once per animation frame,
latest frame only); a command never waits behind frames. Report: each stage's numbers before and after.

### P5k — FSH refresh rate, second pass

- [x] Done: 5fb0a71. Measured: 10–11 → 13–17 frames/s (`FORM REAL,32` held while streaming, one round trip per
  frame); the FSH itself delivers 3.5–4 distinct traces/s at the default settings, so the plot is no longer the limit.
  Pipelining (17.9 frames/s, no more distinct traces) was not kept; the FSH documents no sweep-done query and no point count.

The owner's report (2026-12-11): the FSH in continuous mode (~8 frames/s since P5e) still updates slower than its own screen.
Exploration first: the screen's sweep rate at the same settings, the round trip over the VPN, the time of one `TRAC:DATA?`
in `REAL,32`, and what bounds the plugin's frame rate (trace log); try only documented SCPI ways to read each new sweep
sooner (pipelining the next query, a sweep-done status, fewer points) and keep what measurably helps. Bench rules of
hardware_bench.md and fsh.md hold. Report: frames/s of the plugin vs sweeps/s of the screen, before and after.

### P5l — Web UI visual design

- [x] Done: 8f852b0. Three proposals went to the owner, who chose C (left sidebar of softkeys, dense). Deviations: the
  softkeys come from parameter tags (`webui/src/lib/groups.ts`); the Playwright specs open a group before touching a
  parameter (helper `openGroup`); operation progress is in a status strip under the settings line.

The owner's request (2026-12-11): the UI has no styling and is not attractive; the device panel should look like a spectrum
analyzer's screen. Layout (owner):
- The spectrum plot is the center of the view.
- Above the plot: the current settings (center/span or start/stop, RBW/VBW, reference level, sweep time, device state).
- Below the plot: a softkey-style menu grouped by function, as on an analyzer's front panel: a key opens its group's options
  (Frequency: start, stop, center, span; Bandwidth: RBW, VBW; Amplitude: reference level, range; Sweep; …). The FSH20's
  menu structure is a good model; it need not be identical. The groups come from the parameters' tags, so every plugin fits.
- Room for what later steps add: several traces, markers, measurements (P6, P7b).
- A dark/light colour scheme switch (remembered by the browser, the system's preference by default).
Decision gate: two or three design proposals within this layout (Playwright screenshots of the device list and a device
panel with a plot on the sim, both schemes) for the owner to choose from; then the chosen design over the whole UI, with the
existing Playwright tests still passing and plain CSS (no new UI framework unless the owner picks one).

### P5n — Device list: live discovery, closing, readable names

- [x] Done: cd69b65. Discover takes 1–80 ms (FSH over the VPN the slowest); interval 2 s after each round. Follow-up
  P5n-r1: `devices.list` carries the serial, so no screen caches discovery rounds.

The owner's request (2026-12-11): the device list page discovers by itself instead of with a button; an open device can be
released from the list; devices are shown by a readable name, not by the session id (`d1`). Scope: `devices.discover`
repeated while the list page is shown (an interval that keeps every plugin's discovery cheap: measured per plugin, and
never one call before the previous one ended); a Close button per open device (`device.close`, protocol.md); every view
names a device by its `label` plus a short serial (`R&S FSH20 · 55/030`), the id only as a detail. Verification: Vitest for the
naming and the scheduling helpers; Playwright on the sim: a device appears without a click, Close releases it.

### P5o — Spectrum analyzer features: survey (documents only)

- [x] Done: 48be14b. 85 functions in 10 groups; the bench check was skipped (an owner `rfb serve` held the FSH). Open for
  the owner: transducer listing (free text vs a read-only `MMEM:CAT?` exception), a `device.position` tag, the Units rule.

The owner's request (2026-12-11): the FSH20 lacks functions that matter on an analyzer (transducers, the units of the
level axis, the GPS position, …). From the manuals of several analyzers (R&S FSH4/8/13/20 SCPI and operating manual,
Siglent SSA3000X Plus, Rigol DSA800, Keysight FieldFox; the tinySA and RSA docs in the repository) a document
`doc/analyzer_features.md`: what analyzers offer over remote control, grouped as on their front panels (Frequency, Span,
Amplitude incl. units and transducers, Bandwidth, Sweep, Trace, Marker, Measurements, Limit lines, Input, System incl.
GPS); per function: which of our devices has it (command), whether the device model can express it today (tag, kind) or
what it needs (a new tag, a list parameter, a position value, …), and whether it belongs to layer 1 (device) or layer 2.
It ends with a proposed order of the next plugin steps. The owner decides on the document. Read-only queries of documented
FSH commands may confirm what the bench FSH20 (V3.50) supports.

### P5p — FSH: full control, in sections

The owner's goal (2026-12-11): every function a user reaches at the instrument's front panel is reachable remotely, done
incrementally, one section per step, in the order of doc/analyzer_features.md "Proposed next steps". The owner's decisions:
- Every documented query is allowed (hardware_bench.md rule 8); transducer names are listed with `MMEM:CAT?`, whose read uses `MMEM:CDIR` only to
  `\Public\Transducers` and back to the directory `MMEM:CDIR?` read before it, in the same round trip as the catalog query (owner, 2026-12-11).
- GPS (decided for the owner from the survey): the FSH and the FieldFox use GPS to geotag results, to show position and
  fix for drive tests and interference hunting, and to correct the frequency reference (FSH
  `SYST:POS:GPS:CORR:FREQ?`). So: the receiver switch and its information screen as parameters (as at the front panel);
  position, fix and satellites as read-only values with the tag `device.position` on the group, so layer 2 and recordings
  carry the position with each frame's provenance; the frequency correction as a read-only value.
- One shared abstraction where the user sees it: every device is used the same way. The same function has the same tag,
  parameter id, label, unit and behaviour on every plugin (device_model.md defines it once), and the web UI is driven by
  tags and kinds only, with no device-specific UI code. Inside, each plugin keeps its own command handling (its own SCPI
  code); no shared SCPI layer and no SCPI translation language (owner, 2026-12-11).

| Section | Scope | State |
| --- | --- | --- |
| P5p1 | Level unit: `UNIT:POW` as `unit.power`, tag `spectrum.level_unit`; `ref_level`, the plot axis and the frame unit follow (the Units rule of analyzer_features.md into device_model.md); open reads the unit instead of forcing dBm and close leaves it as the session set it | [x] see below |
| P5p2 | Transducers: primary and secondary state, selection from the `MMEM:CAT?` list, unit; the frame unit follows a field-strength transducer; the Transducers softkey group of webui.md via the `correction.transducer` tag (`groups.ts`) | [x] see below |
| P5p3 | GPS: receiver switch, position/fix/satellites (tag `device.position`), frequency correction; position in provenance | [x] 3e597fa |
| P5p4 | Trigger, input impedance, reference source (settings fields 17–20) | [x] 918e786 |
| P5p5 | The remaining FSH front-panel functions from analyzer_features.md (trace modes and count, detectors per trace, display, limit lines, …), split further when it is started; it supersedes the document's steps 5–6 (the other analyzers' units and corrections, the RBW filter type and VBW), which stay unscheduled | [ ] |

P5p1 done: 1e7d573 (r1 89f4812). The bench FSH accepts five units without a transducer (dBm, dBµV, dBmV, V, W);
the field units come with P5p2. The continuous status poll reads the unit too, so a front-panel change reaches the plot.
Follow-up P5p1-r1: the `ref_level` range converts with the unit; the full FSH hardware suite passes (15/15).

P5p2 done: 35648e3; FSH hardware 16/16. With no factor selected the FSH leaves the state and unit queries unanswered and
the connection hangs, so the plugin sends them only when a factor is selected; `SEL` takes only a catalog name (an
unknown name would create a file). Follow-up P5p2-r1: a full refresh re-reads the catalog (FSH hardware 16/16). Open: the `.select`
choices in the schema stay the open's until the next schema rebuild (`Device::read` has no sink to report a schema change).

### P5q — LibreSDR in the soapy plugin

- [x] Done: 3c3cc7a. Highest sustained rate 8 MS/s on USB and Ethernet, CF32 and CS16 alike (the
  device's cap; CF32 kept). Deviations: one plutosdr session per process (`busy` on a second open; the module holds one
  static libiio context); the module caches its enumeration, so an unplugged LibreSDR stays listed until the server
  restarts; this driver reports no gaps (no overflow, no stream time). TSan: one `deadlock:libdbus-1.so` suppression for
  the module's mDNS scan.

The owner's request (2026-12-11). The LibreSDR (AD9363, Pluto-compatible firmware) is on USB (`0456:b673`, libiio) and on
Ethernet through a USB adapter; SoapySDR's `plutosdr` module is installed. Scope: `plutosdr` joins the soapy plugin's
driver list (no new plugin); discovery over USB and the network (`soapy:driver=plutosdr,uri=usb:…` / `uri=ip:…`);
schema from the device's ranges; receive only (TX under rule 2 later, with the LibreVNA as the signal source); its
calibration behaviour checked from the SoapyPlutoSDR source like the LimeSDR's; hardware tests as in P5i; the maximum
sustained rate over USB and over Ethernet. soapy.md gains the driver's section.

### P5s — SDRs as spectrum analyzers

- [x] P5s1 done: 0444b9d (r1 a0e31ef). SDR hardware 26/26, asan/tsan 349/349. LO 8 bins outside the window,
  usable band 0.8 of the rate; one capture holds up to `rate_max · 0.8 / 2 − guard`; `rf.*` and `trace.fft_size` are
  read-only results of the window; open: device frequency, span 2 MHz, RBW 10 kHz. Follow-up P5s1-r1: guard 150 kHz + 8 bins
  (the DC skirt measured ~100 kHz wide on the LimeSDR; the rise at 96.0 MHz in the FM window is a station, not the
  skirt); groups without parameters are hidden; the settings line shows 4 significant digits.
- [x] P5s2 done: c7d027f: a window wider than one capture is swept in LO steps and stitched;
  each step's LO at least 6 MHz below its sub-window (P5s2-r1: closer LOs printed 4–10 dB floor steps at the seams,
  measured with moved seams and single captures); `max_trace_points` 32768; LimeSDR 70–1000 MHz in 51 steps, LibreSDR
  400–500 MHz in 45 steps (8 MS/s); the `iq` stream is silent while stepped. SDR hardware 29/29, asan/tsan 366/366.
- [x] P5s3 done: 3105c6e: `sweep.points` (101–32768, default 1001, coerced to the bin count),
  `detector` (peak, neg_peak, sample, rms), `trace[1].mode` (clear/write, max/min hold, average of N frames' power) and
  `trace[1].average_count`, plugin-side; average 20 narrows the LimeSDR floor spread 6×. SDR hardware 31/31 (the rate
  test passed alone), asan/tsan 376/376.

The owner's report (2026-12-12): on the LimeSDR and the LibreSDR the plot rescales on every frame (the soapy schema has no
`spectrum.ref_level`/`spectrum.display_range`, so the plot has no fixed level axis and the Autoscale switch has nothing to
turn off), and the Frequency group holds only the center frequency. An SDR is used like an analyzer (consistency rule of
P5p): the same ids, tags, labels and units as the FSH and the tinySA.

- **P5s1** — level axis and window. `ref_level` (dBFS) and `display.range` (dB) as plugin-side display values (as in the
  sim); `start`/`stop`/`center`/`span` and `rbw` with the analyzers' tags. The plugin places the LO outside the displayed
  window (offset by half the span plus a guard), samples wide enough to hold the window, and crops the FFT to it, so the LO
  leakage (DC spike) and the IQ images of in-window signals fall outside the plot; RBW sets the FFT size. Spans up to what
  one capture holds. Web UI: a device without level tags keeps a stable axis (not per-frame) unless Autoscale is on.
- **P5s2** — wide spans: a span wider than one capture is swept in LO steps (each placed as in P5s1) and stitched into
  one trace frame, with the sweep progress of the other analyzers.
- **P5s3** — the analyzers' trace settings on the SDRs (owner, 2026-12-12): `trace[1].mode` (clear/write, max hold, min
  hold, average), `trace[1].average_count` and `detector` (how the FFT bins of one output point combine: peak, sample,
  average/RMS), with the ids, tags, labels and `tag_value`s of the device model §5 table, computed in the plugin.

### P5u — Web UI input fixes (before the final review)

The owner's report (2026-12-12): a frequency typed with a lower-case `g` (`1g`) is ignored without a message
(`parseQuantity` knows only `G`); a field whose text cannot be parsed must say so beside the field. A `coerced` outcome
shows the value the device applied ("coerced to 120 kHz"), so the user sees what happened; a value outside the
parameter's range stays `coerced` to the nearest limit, as the analyzers do on their front panels.

- [x] Done: c4c4a73. Open: the FSH still rejects an out-of-range number (no recording of its answers to clamped
  commands); tinySA window/attenuation/sweep_time/display_range coercions have no recorded test.

### P5v — Code style and project structure (before the final review)

The owner's review (2026-12-12). Done before P5p3, so the remaining steps are written in the new form.

- **Naming:** no `_` suffix on members (`mutex`, not `mutex_`); every name says what the thing is (`elapsed`, not
  `time`). **Loops:** range-based `for`; `std::views::iota` when only an index is needed, `std::views::enumerate` when
  both are; each project's private header brings them in with using-declarations inside the project's namespace
  (`using std::views::enumerate;`, `using std::views::iota;`), so calls read `enumerate(points)`. **clang-tidy:** no warnings under the repository's `.clang-tidy` (what clangd shows in the editor), or a
  justified `NOLINT` naming the check. These rules go into doc/development/conventions.md.
- **Monorepo of CMake projects:** sdk/device, sdk/transport, server, each plugin (and webui) is a project with the same
  layout: `src/`, `src/include/` (public headers), `src/include_private/` (private headers, inline helpers), `tests/`,
  and its own `cmake/` only where it differs from the shared one. `cmake/requirements.cmake` is split per project (each
  project names its own dependencies). The shared presets and the root CMakeLists.txt still build and test everything.
- **Plugins split by concern:** the single `<name>_device.cpp` files (1400–2400 lines) are split into files by concern
  (schema, read/write, acquire, the protocol or library seam, …); functions that must be inline go to private headers.

Steps: P5v1 conventions.md, `.clang-tidy`, the CMake layout and the sim plugin moved to it as the pattern; P5v2–P5v7
one project each (tinysa, fsh, rsa, soapy, sdk, server): split, rename, loops, clang-tidy clean, no behaviour change,
the unit tests unchanged and green.

- [x] P5v1: 6e6a4b8. clang-tidy warnings before the move: sdk/device 486, sdk/transport 61, server 439, sim 456 (now 0),
  tinysa 414, fsh 550, rsa 496, soapy 446.
- [x] P5v2: fef78e2 (tinysa 0 warnings; hardware 11/11).
- [x] P5v3: ee5f2c7 (fsh 0 warnings; hardware 17/17, asan/tsan 319/319).
- [x] P5v4: 5f9a422 (rsa 0 warnings, was 475; unit 37/37, asan/tsan 37/37; not run on hardware, the RSA is not attached).
- [x] P5v5: 3117b99 (soapy 0 warnings, was 387; unit and asan/tsan 51/51; hardware 30/31: the LimeSDR wide-window seam test fails as before P5v5).
- [x] P5v6: 1b05902 (sdk 0 warnings, was 547; no public rename, ABI unchanged; asan/tsan 76/76; hardware tinySA 14/14, FSH 18/18).
- [x] P5v7: 9d40cf7 (server 0 warnings, was 270; asan/tsan 43/43; plain 395/395). P5v done.

### P5x — Coupled values read back after a write

The owner's report (2026-12-12, bench-verified): the tinySA recomputes the RBW (auto) and the sweep time from the span
and the RBW, and the plugin read back only part of them, so the web UI showed RBW 100 kHz while the device held 1 kHz
and a sweep time of 1.857 s. A write reports in `changed` every value it changed, including the values the device
recomputed; every plugin is checked against this.

- [x] P5x: 026dafe. FSH, RSA and Soapy already diffed their whole state; the sim missed `noise_floor`. tinySA hardware
  12/12, asan/tsan 315/315.

### P5y — Open reads the device's settings

The owner's rule (2026-12-12): opening a device reads its configuration and changes nothing but what the bench safety
rules and remote operation strictly need, each listed with its reason in the plugin's document; close puts back what
open had to change. Today the tinySA open sets RBW and attenuation to auto, LNA off and spur auto; the RSA presets.

- [x] P5y: 9ade3bf. tinySA open sends only `output off` and `mode low input` (the mode is unreadable); RBW auto,
  attenuation auto, LNA and spur show no value until written. FSH, soapy unchanged and classified; RSA preset kept,
  unverified (not attached). FSH stays in single sweep after close (`INIT:CONT` has no query). Hardware tinySA 13/13,
  FSH 17/17, asan/tsan 319/319.

### P5z — Open and close change nothing; full control (after P5v3)

The owner's rules (2026-12-12), replacing P5y's safety class and P5y-r1: open only reads and close only ends the session;
neither changes the device's state, outputs included. The plugin has full, autonomous control: each operation sends what
it needs when it runs (an acquisition sets the sweep mode it needs, not open). Bench limits are rules for tests and
agents, never plugin code: generator levels range over the device's own limits, generator modes are offered.
- Every plugin: move each state-changing command of open (tinySA `output off`, `mode low input`; FSH `INIT:CONT OFF`,
  `FORM ASC`, `FREQ:MODE SWE`, `TRIG:SOUR IMM`; RSA preset; LibreVNA) into the operation that needs it, and close
  writes nothing but the end of the session; where an operation changed a sweep state for itself (FSH continuous),
  its end puts that state back.
- Remove bench limits from code: RSA `generator.level` clamp, FSH `SOUR:TG:POW -40`, the tinySA generator mode is
  offered; device_model.md loses "a safety limit stays a limit" and the safety class of open.
- Soapy: open writes no frequency (the window is placed around the LO it reads), so open/close does not move it.
- [x] Done: 262e6b3 (SDR test fixes by the reviewer). Hardware tinySA 14/14, FSH 18/18, LimeSDR/LibreSDR pass but the
  LimeSDR wide-window seam test is flaky on the bench (also before P5z); asan/tsan 324/324. Open: the FSH single
  measurement stays in single sweep, keeping its data (owner, 2026-12-13); a close during the first acquire's stream setup takes up to ~2 s.

### P5h2 — Hardware test tiers

The owner's rules (2026-12-12): a test never assumes a device configuration; it writes the state it needs first. Basic
tests (label `hardware`): discovery, open, read, write and read back, frames arrive — communication only. Advanced tests
(label `hardware_rf`, run only when `RFBENCH_RF_SETUP` names the cabling): measurements over a known RF path (S21 on a
thru, a generator into an analyzer). In production no test needs two devices at once; today's cross-device tests may
stay until their replacements exist.
- [x] 6cf834b: 76 basic, 12 advanced (RFBENCH_RF_SETUP names, sdk/test_support). Basic tier passes on every attached
  device; `ctest -L '^hardware$'` runs the basic tier only. Bench cabling of 2026-12-13: LibreVNA port 1 → 3 dB → port 2
  (`librevna_thru`, both LibreVNA advanced tests pass), an antenna on the LibreSDR's RX1A (`libresdr_antenna`, seam test passes).

### P5ws — Workspace: panels and tabs in the web UI

The owner's idea (2026-12-12): tabs or a window system of draggable, resizable panels, so several views of one or more
devices sit side by side (for the VNA: VSWR, magnitude/phase and Smith chart at once); the waterfall gets display
settings. Proposal and owner decision first; before the VNA views.

The owner chose proposal A (2026-12-12; prototypes in `build/p5ws/`, not committed): a split grid of tiles with draggable
dividers, each tile with its device and view, split/maximize/close, presets 1, 2 side by side, 2 stacked, 1+2, 2×2 per
device kind, tabs for whole layouts, no library.
- P5ws-1: device session store shared by the panels, view registry by stream shape and tags, `Plot.svelte` split into
  trace and waterfall views (waterfall display settings per panel), versioned layout model in localStorage with
  export/import; the screen unchanged. [x] 521d961.
- P5ws-2: the grid of proposal A on that model. [x] 3d7c914 (merge b007613). Vitest 168, Playwright 42; 60 redraws/s
  as before. Open: a preset replaces a mixed tab's tiles; no tab rename; no way to clear a saved default.
- P5ws-r2: Run/Stop and Single in the device bar, "All devices" a button, devices.discover/list sorted by plugin,
  label, address; a tile names its device by address (layout version 2, "not open" tile with Open); multi-device e2e
  (three sims, 12 tests). [x] merge 362657d. Vitest 177, Playwright 56.
- P5vna: VNA views (VSWR, magnitude/phase, Smith) on a simulated VNA; VNA devices start in 2×2, sim noise −110 dB (owner
  2026-12-13). [x] merge 4ac9bc0.
- P5ws-3 (only if the owner asks): drag panels to rearrange, tab groups. [ ] Owner 2026-12-13: not now.

### P5ux — UI research and five variants (after P5z)

The owner's request (2026-12-12): with two devices in one tab it is unclear which device the sidebar controls. Strata
researches SA and VNA user interfaces from screenshots and manuals (LibreVNA-GUI, NanoVNA-Saver, Keysight, R&S, Anritsu,
Copper Mountain, Tektronix, SDR software) and builds five clickable variants on the tile workspace (SA with waterfall,
VNA with four views, an SA and an SDR side by side) for the owner's choice. P5ws-r1 fixes Take control per device first.
- [x] Research in strata/v2/ux/research.md, variants in build/p5ux/. The owner chose variant 3 (2026-12-13): a rail with
  one card per device (control, menus, calibration state); tiles are views only.
- P5ux-1: build variant 3 in the web UI. [x] Vitest 181, Playwright 61. Open: P6 places markers.

### P5w — Repository cleanup (after P5r)

The owner's request (2026-12-12): after the LibreVNA step, remove `attic/`, every placeholder and every piece of outdated
information; the repository keeps only what the project uses now.

### P5t — Repository quality reviews (repeated)

- [x] First run done: ba5fb89. code 4 rounds (86/86/85/86), documents 4 rounds (88/84/89/93);
  minor fixes applied, asan/tsan pass. The confirmed important findings (RSA `reference_level` id, sim negative span,
  RSA redundant `generator.output` zeroing `display.range`, FSH `settle()` marking a measurement lost, two stale document
  rows) and the id/label divergences across plugins go to P5t-r1.
- [x] P5t-r1 done: 742b88a: the two bugs fixed with a test each; one id, label and unit per
  tag on every plugin (device_model.md §5 table; RSA `ref_level`, tinySA `preamp`, sim `trace[1].mode`); `ref_level` shapes
  data where it sets the input range (FSH, RSA) and not where it is a display value; sim rejects a negative span like the
  others. asan/tsan 355/355, tinySA hardware 11/11, FSH 16/16; RSA hardware not run (not on USB).

The owner's request (2026-12-12): Strata reviews the whole repository, at least a few times over the plan: one review of
the code (quality, agreement with plan.md and the documents, good practice) and a separate one of the documentation. Each
is a fix loop with a fresh reviewer every round. Important defects that the loop confirms (not refuted) are not fixed by
Strata: they go to Claude in the report for a decision. Runs after P5s1 and then between larger steps.

### P5r — LibreVNA plugin

- [x] Done: 81005df (merge 6414f2b). Analyzer, network analyzer, generator and tracking generator through a private
  headless LibreVNA-GUI; 67 unit tests, 8 recordings, hardware 10/10 + thru test skipped (no thru on the bench). Open waits
  500 ms before its connect (a quick reconnect never starts the first sweep, Q19).

The owner's request (2026-12-11), earlier than P9. The LibreVNA through LibreVNA-GUI's SCPI server (headless). Document
first (doc/plugins/librevna.md from TEMPLATE.md, the review loop): VNA mode (S-parameters, sweep, IF bandwidth, stimulus
power, calibration with the LibreCAL) and spectrum analyzer mode, mapped to the device model's tags (new tags for VNA
functions as device_model.md changes, shared with the FSH's VNA mode P7b). Bench: port 1 → 3 dB → LibreSDR RX1A, stimulus
≤ −20 dBm, output off at the end of every test; the LibreCAL's serial port stays closed (the GUI drives it over USB if a
calibration step needs it — decided in the document step). Then the plugin, its unit tests on recordings and its hardware
tests.

### P5m — Waterfall

- [x] Done: 619c5b8. A Waterfall switch per plot (stored per device and stream), one row per frame, turbo colours
  on the plot's level axis, cleared on a window change; 1.15 ms a row at 10001 points. Open: one channel only.

The owner's idea (2026-12-11): a waterfall (spectrogram) of the trace stream under the spectrum plot, switchable per plot,
drawn in the browser from the frames already received (canvas, one row per frame, colour scale tied to the level axis).
Built in P5ws-1 (`WaterfallView.svelte`, the waterfall view of a trace tile with its display settings per panel).

### P5g — Data path throughput

- [ ] Not started.

The owner's requirement (2026-12-10): the RSA's full IQ stream and other real-time analyzers and SDRs bring a large data
rate; processing must stay efficient. Scope, measured before it is changed:
- A benchmark executable (`bench/`, not in CTest by default) drives the sim's `iq` stream, the LimeSDR's (P5i) and a large trace stream through
  `DeviceRunner`, the server's frame encoder, `SendQueue` and one WebSocket client, and reports MB/s, frames/s, CPU time
  and allocations per frame at each stage.
- Targets: the path from `acquire` to the in-process consumer sustains ≥ 112 MS/s complex float32 (~900 MB/s, twice the
  RSA507A's 56 MS/s) on this PC without a dropped block; the WebSocket path sends `latest` frames without blocking the
  device thread, whatever the browser's speed.
- Means, decided from the measurements: frame data in shared, immutable buffers (no copy between runner, server and
  queues), the binary frame header and data written once per frame and shared by every client, no per-sample work in
  JSON, buffers reused across frames, `iq` blocks delivered in place.
- The step report lists each stage's numbers before and after; architecture.md and server.md state the buffer ownership
  rules.
Verification: the benchmark numbers in the step report; unit tests that a frame's data is not copied between the runner and
two clients (same buffer address); ASan/TSan.

### P6 — Layer 2 basics (`measure`)

- [x] merge f7a0c6f: `measure/` library, per-client state, Measure key on the rail card; peak track (default on), next-peak
  excursion 6 dB, active marker, Delta. Open (owner 2026-12-13: not now): keeping the measure settings across reloads.

Decided (owner, 2026-12-13): layer 2 runs in the server (C++). How measurements are presented follows from P5ux-1's rail
and tiles.
Scope: markers (peak, next peak, delta, N dB down), trace averaging in power, max/min hold with the sweep counter, provenance
shown with every trace.

### Q — Owner review 2026-12-13: a complete instrument application

The goal: the web UI replaces the devices' front panels entirely, as a competent application for analyzers and VNAs. The
server is standalone: no vendor application runs beside it. Everything is computed in the server unless the device
alone has the data, and each computation is checked against the device's own result where the device has one
(an advanced-tier test). Fixes first, then the extensions in this order.

Fixes:
- Q1: LibreVNA mode write during a running sweep fails with a stale `*ESR?` reply, so the analyzer mode shows no
  plots (bench 2026-12-13). [x] merge 52fe6b1: `ScpiDialect::abort_grace` (50 ms for LibreVNA) drops the reply
  of an aborted query; hardware test of 8 mode switches under a sweep.
- Q2: a tile whose view its stream no longer offers (a saved layout, a mode change) picks a view that does. [x] 98dd7ef.

Extensions:
- Q3: zero span on every analyzer (span 0: level vs time, `x` in s, sweep time sets the window). [x] 7e8ea14; device model §6
  defines it; the tinySA natively (scanraw start = stop, the frame's `x` in `s` to the device's sweep time), the SDRs from
  IQ in the plugin (soapy.md §3b step 7: the envelope over the sweep time, no iq frames), sim with a modulated tone; the
  FSH matches the definition; the LibreVNA's analyzer mode stays as it is (Q11, its implementation with Q4); the RSA is
  documented (rsa.md §4), not attached.
- Q4: LibreVNA without LibreVNA-GUI: the plugin talks to the device over USB itself (the device protocol of the
  LibreVNA firmware sources); same schema, recordings re-made. Gives the raw data Q7 needs. [x] b11342e; GUI comparison in librevna.md §6
  (S11/S21 within 0.03 dB; SA +9 dB from signal ID, Q7d); thru test passes on `librevna_thru`.
- Q5: markers on the plot (P6b): click to place, drag, a marker table under the plot, Marker → (center, reference
  level, peak left/right, next peak), delta, noise marker (dBm/Hz), frequency counter, keyboard. [x] 1d03442. Decided (part A):
  the marker model gains the kinds `min`, `peak_left`, `peak_right` and `noise` (measurement.md, protocol.md); the noise
  marker computes N = P − 10·log10(RBW · ENBW ratio) + C in layer 2 from the frame's provenance and says so when it
  lacks a term; the frequency counter is **not offered** in Q5 (the FSH's `CALC:MARK:COUNt:FREQuency?` is a device result
  the `fsh` plugin does not expose — P7b — and the server's interpolated peak is the marker's own x, so a counter would
  be fake precision); Marker → Center and Reference level write `spectrum.center` and `spectrum.ref_level` (the task
  note's `spectrum.reference_level` is not a tag; device_model.md §5 fixes `spectrum.ref_level`) and show only with a
  writable tag and control; the plot interaction (click to place, drag, the keyboard map) and the VNA markers follow
  webui.md#layer-2; the hardware
  advanced-tier comparison against the FSH's own noise marker is deferred to P7b, which exposes it. The `measure/` unit
  tests cover each new kind (`min`, `peak_left`, `peak_right` with the excursion, `noise`) and the density rule per
  detector, and that a settings object saved before Q5 still loads; the web UI's Vitest and Playwright tests follow
  webui.md#tests.
- Q6: memory traces and trace math (P6c), in the server: slots per device stream, shown beside the live trace,
  data − memory in dB, data / memory (complex) for a VNA, saved to and loaded from a file. [x] c009d42 Decided (part A): the
  slots are MEM1–MEM4 per client and trace stream — the FSH keeps one memory trace per live trace (two traces, two
  memories, Operating Manual §3.2.5.4), Siglent, Rigol and FieldFox carry four, and four covers the survey; the names
  are MEM because the marker names M1, M2, … belong to the markers — and they belong to the client like the other
  layer-2 state, dropped when it unwatches or disconnects, the file being the persistence across sessions; the file is
  the protocol's binary frame encoding of the stored frame whose `measure` header carries only the slot's trace mode
  (no counts, markers or `memory_math`), lossless and with the provenance; the
  math replaces the displayed live trace — data − memory in dB on real channels (the difference on the dB scale), data /
  memory complex on VNA channels — and is refused with a stated reason when the memory's x axis does not match the
  frame's, with no interpolation (the FSH manuals state none: the memory trace is a bitmap); markers may sit on a memory
  (`trace`), the readout and the marker table saying which trace. Q6 delivers: the memory slots and the trace math in
  `measure/`, the server's `measure.store`, `measure.clear`, `measure.save` and `measure.load` with the `memory_math`
  setting, the memory drawn beside the live trace in the trace and VNA views, the `measure/` unit tests (store and
  clear, the math's numbers by hand, the x-mismatch, channel-mismatch and empty-slot refusals, markers on a memory, and
  the cost
  test at 10001 points with the math on), the server's tests of the fan-out recording the frame layer 2 processed for
  the client (before the trace math) in the
  client's memory and of the four methods (the save → load round trip byte-exact, the malformed and mismatched file
  refusals), the web UI's Vitest and Playwright tests of webui.md#tests (`memory.spec.ts`), and the LibreVNA thru
  division as an advanced-tier hardware test: the S21 of the thru divided by its stored memory reads ≈ 0 dB / 0° over
  the sweep within a stated tolerance (the medians of the two sweeps differ by the receiver noise at the test's IF
  bandwidth).
- Q7: completeness audit: per device a table of what its API or hardware offers, what the plugin has, what is missing;
  the gaps become steps. [x] doc/audit/ (README: ranked gaps, steps Q7a–Q7l, to be scheduled with the owner).
- Q7a (+ the trigger half of Q7h): tinySA analyzer controls and the shared trigger. [x] 49be482 (2026-12-14).
  Delivers, per the owner's decision of 2026-12-13 (one trigger set on every device): the tag `spectrum.trigger`
  and the ids `trigger.mode` (auto/normal/single), `trigger.source` (free_run/video/external), `trigger.level` (the level
  unit), `trigger.slope` (rising/falling) and `trigger.position` (%) defined once in device_model.md §5 Trigger; the tinySA
  gains `trigger.mode`/`trigger.level`, `ext_gain`, `lna2`, `agc`, `avoid` (the audit's "spur avoid"), `ultra` and
  `trace[1].mode` (the device's `calc`; the id device model §5 fixes for `spectrum.trace_mode`) (Q7a rows of tinysa.md §4). Bench evidence (tinysa.md §2, 2026-12-14): the trigger gates the zero-span
  `scanraw` only — under `normal`/`single` the zero-span scan waits for its trigger and `acquire` reports
  `busy_until(max, "waiting for trigger")` (device model §4.5), while a span `scanraw` ignores the trigger; `calc` does not
  change the `scanraw` output; `trigger external` and the high input are **not offered** — the bench firmware rejects both.
  Q7h's trigger half: the RSA's `TRIG_*` API mapped onto the shared ids (`trigger.mode/source/slope/level/position`,
  rsa.md §4), unit-tested on the fake and marked **unverified** (the RSA is not attached); `TRIG_SetTriggerTime` and
  `TRIG_ForceTrigger` are not offered (no shared id). The FSH follows with the tag on its existing `trigger.source`/
  `trigger.slope` — its ids did not change, so its tests and recordings do not. The web UI shows the trigger through the
  tags only and a waiting device shows its note (`waiting for trigger`, webui.md). Presets: not now (owner).
- Q7d + Q7e: the audit's remaining LibreVNA rows on the native driver. [x] adaa892 (2026-12-15) (design fixed in the documents 2026-12-14;
  the code, the bench run and one review round are the step). Delivers, per the owner's decisions of 2026-12-13 (every
  audit row as a parameter, read-only value or action with shared ids where device model §5 has one; the stored
  calibration-table and frequency-correction writes stay never-send; compound devices, sync and the four stages go to a
  separate step that needs two units; the tracking-generator normalisation is Q6's data − memory): the VNA's log sweep
  (`sweep.spacing`), power sweep (`sweep.type` `power` with `sweep.stimulus_frequency` and `sweep.power_start/stop`, the
  frame's `x` in dBm), dwell time (`dwell_time`), fixed power and suppress peaks (`sweep.fixed_power`,
  `sweep.suppress_peaks`); the plugin's own acquisition limit (`acquisition.limit`: delivered frames per continuous run —
  the audit's `VNA:ACQ:LIMit` is the graph-limit PASS/FAIL query); armed single sweeps on standby + `InitiateSweep`
  (adopted only if the bench shows lower latency); the analyzer's signal ID (`signal_id`, default the GUI's on), DFT
  mode (`dft_mode`, the GUI's derivation), settable point count, PORT2 trace (`trace[2].enabled`, a schema change as in
  sim), ARC/ASC choice (`apply_receiver_correction`, `apply_source_correction`); the reference in and out
  (`clock.source` — the shared id device model §5 Reference fixes, the FSH's, the RSA's and the SDRs' — and `reference.output`); read-only
  `temperature.source/lo/cpu`, `frequency.correction` (ppm) and the stored amplitude tables
  (`calibration.source`/`calibration.receiver`). Signal ID first: the §6 GUI comparison repeats with the signal ID on in
  both and the +9.15 dB offset must close or be explained (librevna.md §6); audit rows closed in audit/librevna.md.
- Q7f: SDR receive controls (LimeSDR, LibreSDR) through the Soapy seam and libiio. [x] 5e80788 (2026-12-14; design fixed in the
  documents; the code, the bench run and one review round are done in this step). Delivers, per the
  owner's decisions (soapy.md §2a, §2b, §3b step 4, §4, §6f, §7; the audit rows closed in limesdr.md and libresdr.md):
  `rf.sample_rate` and `rf.bandwidth` as settings with `.auto` flags (device model §5 — the derivation stays the
  default; a fixed rate coerces the span to one capture and ends the stepped sweep), `rf.oversampling`, `rf.gfir`,
  `rf.dc_offset_mode`, `rf.dc_offset.re/.im`, `rf.iq_balance.re/.im`, `rf.iq_tracking`, `agc.mode`, `clock.source`,
  `clock.reference_rate`, `clock.master_rate`, `rf.freq_correction` (run time only, nothing stored), `rf.rssi` and the
  `status.*` sensors (polled in `acquire`), `info.hw_serial`/`info.fw_version`, and the `calibrate_rx` action (Lime
  `CALIBRATE_RX` over the chip's internal loopback, **unverified on the bench**; the streams keep `skipCal`). The
  libiio rows travel through the plugin's own context over `ip:` only — over USB libiio resets the device's pipes when
  a context is created (libiio v0.26 `usb.c`), so they are absent there, not faked. The bench (2026-12-14, soapy.md §7)
  found the LibreSDR's firmware does not carry the DC/IQ tracking attributes, so `rf.dc_offset_mode` and `rf.iq_tracking`
  are absent on it on both transports; `rf.rssi` is the `rssi` of `ad9361-phy` `voltage0` (not `in_voltage0_rssi` of
  `cf-ad9361-lpc`); `rf.freq_correction` (`xo_correction`) is not in ppm and refuses writes outside a narrow window
  around its read value. Open: the Pluto `calib_mode` (attribute unverified, no source on this machine), the
  absolute-level calibration table (owner decides).
- Q7h (rest): RSA VBW, traces 2 and 3, the power unit and the generator frequency. [x] 75d1316 (2026-12-14).
  `vbw` + `vbw.enabled`, `trace[2/3].enabled/.detector` (a change of the enabled traces is a schema change; frames
  carry trace 1 and the enabled traces), `unit.power` (dBm/W/V/A/dBmV; `ref_level` converted at 50 Ω, a schema change)
  and the read-only `generator.frequency` (the center) (rsa.md §4). Bench 2026-12-14 (`rsa_loopback_30db`): the
  device's V and dBmV traces match the plugin's conversion within 0.1 dB; `actualVBW` reads 0, so `vbw` is read from
  `Spectrum_Settings.vbw`.
- Q7i: RSA system controls. [x] 31c45a6 (2026-12-14).
  `clock.source` (internal/external/gnss/user), `clock.reference_rate`, `gps.receiver`, `gnss.system`, `gnss.antenna_power`
  (now rw), `position.*` from the receiver's GGA sentences, the GNSS frequency and time corrections with their status,
  `status.reference_time_source`, the power and battery status (absent on the bench unit: `POWER_GetStatus` 3502), the
  acquisition flags and device events after each frame, and the `align` action behind its prompt (rsa.md §4). Bench
  2026-12-14: the alignment (1.85 s, clears `alignment_needed`) and the source round trip pass (external without a
  reference: 3009, stays internal); the spectrum path reports no overrange even with the trace saturated; GNSS and
  position are unverified (no antenna).
- Q7k: FSH minor settings and the FSH's own marker results. [x] 05ad7b6, daaef41 (2026-12-14).
  Delivers, per the owner's decisions (fsh.md §2–§5, device model §5 "Device marker results", measurement.md): the
  settings `freq.offset` (`shapes_data` — it shifts the measurement window, the read-back center already carries it),
  `sweep.center_step`, `display.ref_position` (the bench unit takes 0 although the manual says 1–10 and rounds to whole
  numbers), `display.scale` (log/linear; `TRAC:DATA?` keeps the level unit under `LIN`, so display only) and
  `trigger.level` (the shared id; `TRIG:LEV:VID`, a percentage of the reference level 0–100, **not** the level unit the
  id is defined with — device model §5 amended with the bench evidence, fsh.md §3 M19: the write is accepted in every
  span and kept, only the `VID` source itself needs zero span) as fields 23–27 of the settings query; `FREQ:SPAN:FULL`
  is an event with no query and no state (`-113`) and the autoscale/span-previous stay UI helpers, out by the owner's
  decision; channel tables: not now (owner). The device's counter, noise marker and N dB down are three actions
  (`frequency_counter`, `noise_marker`, `ndb_down`), each running one synchronised single sweep at marker 1 with full
  state save and restore (a valid result needs the sweep; the counter query while the counter is off gets no reply).
  Bench evidence 2026-12-14 (fsh.md §3 M19–M28): the noise marker averages 9 pixels; the layer-2 comparison — the
  2026-12-14 bench probe, which the advanced test (`server/tests/hw_measure.cpp`) reproduces — measured −1.60 ± 1.49 dB
  with the sample detector and +0.51 ± 0.55 dB with the RMS detector: the 2.51 dB correction stands, no `measure/`
  change; the counter-vs-signal comparison is **not runnable on this bench** — the tracking generator is undefined in
  `SAN` (−113, queries unanswered, M28) — so the counter test checks protocol and no-value answers only. The Q7k
  hardware tests (two basic, one advanced) pass on the 2026-12-14 evening bench, and the six unit tests replay their
  recordings. daaef41: a pause no longer aborts a query in flight — its late reply had become the marker save reply.
- Q7m: traces — several layer-2 traces per stream, a Traces tab, overlay or one plot per trace. [x] 1691cc3 (2026-12-14)
  The owner's request (2026-12-14): each trace has a detector and a trace mode on the reference instruments; a separate
  tab should manage traces; with more traces, each on its own plot and all on one plot. Delivers (design in
  measurement.md#traces, protocol.md#layer-2, webui.md#layer-2, device_model.md §5 Device traces): per (client,
  stream) layer 2 holds traces 1–6 — source channel, mode `clear_write`/`average`/`max_hold`/`min_hold`/`view`/`blank`,
  own average count, colour slot — processed per trace on its source channel (two traces on one channel need no device
  trace); the processed frame carries one channel per non-blank trace plus the unsourced raw ones; markers carry a
  trace number (default 1) and read on that trace's result; memories store from a trace (`measure.store` `trace`,
  default 1) and record its mode and number; `measure.set` gains `traces` (the old `trace_mode`/`average_count` set
  trace 1, protocol version stays 1) and the header gains the per-trace `traces` entries with the Q6 top-level fields
  as the lowest-numbered non-blank trace's mirror; the card's Traces key opens the Traces tab (trace rows with source,
  the device's per-channel detector, mode, count, show; the device's enable and trace-mode rows; the memory rows moved
  from the Measure key) and a trace tile switches overlay (default) or split (one plot per shown trace, shared x zoom),
  stored in the tile layout, the stylesheet's trace colours extended to six per scheme. Tags: `spectrum.trace_enabled`
  on `trace[n].enabled` and `spectrum.detector` on
  `trace[n].detector` — the RSA's and the sim's code change is the tags only. No hardware: everything on the sim.
  Verification: `measure/` unit tests (two traces on one source: clear write and max hold; per-trace average counts;
  blank not computed; view frozen; a marker on trace 2; store from a trace), the server's protocol tests (the `traces`
  settings and their refusals, the legacy migration, the per-trace header, the store's trace), Vitest for the panel
  models and Playwright e2e (`traces.spec.ts`: the Traces tab, overlay vs split, a marker on trace 2); each new test
  break-checked once.
- Q12: fuzzing of the parsers of untrusted input; every finding a regression test. [x] a6a4adb (2026-12-15)
- Q13: code coverage measurement and the report of the real gaps. [x] ea768b9 (2026-12-15)
- Q13b: tests for the offline gaps of the Q13 report. [x] 55dde12 (2026-12-15)
- Q14: a generic plugin conformance suite in the SDK; every plugin runs it offline. [x] c78c293 f89229a (2026-12-15)
- Q9: EMI receiver and advanced measurements: research what R&S (ESR, ESW, ESL, FSH/FPH EMI options), Keysight (MXE,
  N9048), Rigol, Siglent and Tekbox offer (scan tables, CISPR detectors and bandwidths, limit lines of the standards,
  transducers, preview and final scan, margins, peak lists, reports) and the analyzers' measurements (channel power,
  ACLR, OBW, SEM, TOI, harmonics, phase noise); the owner chooses the scope; then steps. Research [x] doc/research/ (steps Q9a–Q9l, owner questions). Scope (owner 2026-12-15): Q9a, Q9c, Q9d, Q9f,
  Q9i, then Q9k after Q10 and Q9j after Q8; Q9b, Q9e, Q9g, Q9h, Q9l wait in the backlog. Q9a limit lines 3c6a537 f8fc62d (2026-12-16). Q9c spectrum measurements 033ed69 cda9442 (2026-12-16). Q9f zero-span measurements 2d7d1ec (2026-12-17). Q9d VNA formats 547bff3 (2026-12-17). Q9i VNA time domain 99b4412 (2026-12-17). [ ]
- Q10: IQ mode for the SDRs (and the RSA when it can be attached): research what a real-time analyzer offers, then
  views (I/Q vs time, constellation, spectrogram, demodulation), IQ recording and playback, and the RSA's DPX spectrum
  and spectrogram (Q7j, owner 2026-12-14: one design for the spectrogram and persistence views). Last but one. [ ]
- Q11: export (CSV, Touchstone, recordings) and screenshots. Last. [ ]
- Q8: VNA calibration in the server with the LibreCAL: a LibreCAL plugin (USB serial: its stored coefficients, the
  standard switch), SOLT one- and two-port from raw data; LibreVNA first (after Q4), the FSH VNA mode after P7b if the
  FSH gives uncorrected data. Checked against LibreVNA-GUI's and the FSH's own calibration. after Q11 (owner 2026-12-15). [ ]
- Q15: every server message in protocol.md, then a test for each (owner 2026-12-15). b8540e5 (2026-12-16); the events device.opening, unresponsive, log and progress are tested only in the SDK runner (the sim cannot raise them): with Q18. [x]
- Q16: markers placed and dragged by hand must be intuitive; two Peak markers with Track must not sit on the same
  peak (owner 2026-12-15). With the W1 layout step. Done in W4b (5eb12ba). [x]
- W4: the web UI menus after the owner's prototype review (2026-12-15; prototype build/w3ux approved with corrections;
  research doc/research/webui_layout.md). W4a: page shell (General card, no title bar or preset row), rail hidden by
  default as an overlay, tile device names, readout corner with every marker, common chips in the device's menu order,
  aligned grid, auto+value lines, SI text inputs. dc0061d (2026-12-15). [x] W4b: Traces (device traces, "+ Add trace" server traces with
  math, memories), Markers chip (sections, Clear all, chain rule), Measure only measurements, FSH schema gaps. b262f78 5eb12ba (2026-12-16); the FSH has one trace in the plugin, so View and trace[2].detector wait for P5p5. [x]
- Q18: stable device ids `plugin_serial` (e.g. `fsh_55030`, `_` so ids are safe in links; owner 2026-12-16) in place of
  `d0`; the web UI shows no client ids. 0c71aca 98d9477 (2026-12-16); the four Q15 events tested through a test plugin. [x]
- Q17: overload and dangerous input level shown on the plots (owner 2026-12-15): the device's own overload flag where
  it has one (RSA overrange event, FSH status, LibreVNA, SDR clipping computed in the server from IQ) and a warning when
  the level nears the device's maximum safe input; one shared tag in device_model.md first, then plugins and the web UI. 13548d0 (2026-12-16); the real devices' maximum levels in Q17b. [x]
- Q17b: `device.max_input_level` of the real devices from their data sheets (rsa and fsh follow the attenuation). 019ccde (2026-12-16); rsa seen on the hardware 2026-12-18 (`ARsaMaximumInputLevelFollowsTheAttenuationAndTheCenter`), fsh not yet. [x]
  Backlog (owner 2026-12-15, not now): an "internal distortion check" action that steps the input attenuation by
  10 dB and flags spectrum lines that move (products of a strong signal outside the span).
- QR: everything that needs the RSA507A before it is detached (owner 2026-12-15): baseline, frame rate (F2/F3),
  the unverified trigger and events, zero span from IQ, the `iq` stream, IQ and DPX recordings for Q10/Q9. [x]
  2b437bc..9a32e2c (2026-12-15); RSA hardware 21/21 before the RSA was detached; the review fixes' two hardware-test
  deadlines run on the device 2026-12-18 (trace ready in 0.6–6 ms against the 5 s).
- P7b: FSH network analyzer mode and tracking generator. [x] 9518e8c 2e693fe (2026-12-15)
  Per the owner's goals (fsh.md §2–§5): `mode` becomes writable to `network_analyzer` (`INST NAN`; the mode switch of
  fsh.md §2b, 12–16 s in the recordings, 3.7–11.6 s on the 2026-12-15 bench, M31; the limit stays 18 s); the NAN schema
  carries `sweep.start/stop` (100 kHz to min(8 GHz, the top)), `sweep.points` 631, `if_bandwidth` (`BAND`),
  `s_parameters.select` (`transmission` S12 / `reflection` S22 through `MEAS:FUNC:SEL`, the port-2 direction — the
  device refuses S11/S21, M35), `generator.level` (`SOUR:TG:POW`, −40..0 dBm; no `generator.output`: the stimulus is on
  while the sweep runs, device model §5) and `calibration.active` (`CAL:MODE?`/`CAL:STAT?`; the bench runs its factory
  calibration, M38 — the FSH's calibration is never run or written, the standing bench rule; the data is factory-corrected
  and usable as a ratio, M37, so Q8's "if the FSH gives uncorrected data" is not met for this unit); the stream `s_parameters`
  carries one complex channel assembled from `MEAS:FORM MPH`'s `TRACE1` magnitudes (dB) and `TRACE2` phases (degrees)
  with the `STAT:QUES` flags (M34); `SOUR:TG:AUTO ON` keeps the TG tracking (M33). Markers in `NAN` are layer 2's
  (Q6/Q7m); the native measurements are Q9's; the web UI shows the stream through the existing VNA views. Bench evidence
  2026-12-15 (fsh.md §3 M29–M40; the probe logs in `~/Dokumenty/strata/p7b_probe/`): the task's advanced item "TG reads
  its level minus ~10 dB in SAN" is not runnable as written — the TG is a NAN-only subsystem (M30) and the FSH reports
  the factory-corrected ratio, independent of the TG level (M37) — so the advanced test asserts the thru's S12 median
  within −10 ± 1.5 dB and its spread below 1.5 dB in `NAN` instead.

Owner 2026-12-13 on the audit and the research: the proposed order stands (Q7: trigger on tinySA and RSA, SDR receive
controls, LibreVNA SCPI extras first, then the rest of doc/audit/README.md Q7a–Q7l; Q9: Q9a–Q9d after Q5 and Q6, then
Q9e onwards as doc/research/README.md). The bench has no other equipment (no LISN, pulse generator, antenna factor
file): a function that needs it is built and marked unverified in its document. File formats for limits and reports:
undecided, not now.

### Later steps (planned after M1)

| Step | Scope |
| --- | --- |
| P7a | Done: 9ef4b50 and the review fixes 5794558. R&S FSH20 plugin `fsh` in spectrum mode over SCPI/TCP, as [fsh.md](plugins/fsh.md) specifies; 30 unit and 10 hardware tests; M1–M9 measured into fsh.md. No deviations beyond recording timing |
| P8 | Spectrum from IQ in layer 2 (the SoapySDR plugin is P5i/P5q) |
| P9 | Moved to P5r (LibreVNA plugin) |
| P10a | Done: deb87fd and the review fixes after it. Tektronix RSA plugin `rsa`, in-process, as [rsa.md](plugins/rsa.md) specifies; 33 unit and 10 hardware tests. Deviation: the generator-off bound is 20 dB below the peak plus a flat spectrum (noise peaks reach −75 dBm) |
| P10b | process host `rfb-plugin-host`; the `rsa` plugin moves into it unchanged |
| P11 | relay (`remote` plugin) |
| P12 | Windows build |
| Final | clang-format, cmake-format, cspell, clang-tidy over the whole tree; CI lint job |

## Reference material

`attic/v1/` holds the previous implementation. Its drivers (`attic/v1/plugins/`), recordings (`attic/v1/tests/data/`) and
device documentation (`attic/v1/doc/functional/instruments.md`) are reference for device facts and quirks only; no code is
built from there and nothing new may depend on it.
