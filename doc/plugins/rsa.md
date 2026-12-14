# Plugin `rsa`: Tektronix RSA507A

Step P10a implements the spectrum analyzer with the tracking generator, in process (the process host of P10b does not change it). Facts come from four sources, cited in short form: **SoapyRSA**
(`SoapyRSA/doc/rsa507a.md`, `doc/user_guide.md`, `src/`), **v1** (`attic/v1/plugins/rsa/`, `attic/v1/doc/functional/instruments.md`), **header** (`RSA_API.h` 1.0.0014, the installed library) and
**notes** (`RSA_API_Release_Notes.txt`, `README_Install.txt` of 2.0.0096). **Bench** is what sysfs shows for the attached unit (read on 2026-12-10). A fact that only a measurement can settle is listed in
§5 "P10a measurements", next to the hardware test that measures it.

## 1. Identity and connection

- USB, vendor `0699` (Tektronix). A USB device is an RSA when its vendor ID is `0699` **and** its product string starts with `RSA` **and** its USB serial is not empty; the plugin does not match on the product ID (`a500` = RSA507A on the bench).
- The USB serial string is the analyzer's serial number (`B010676` on the bench unit); `open` compares it with `DEVICE_GetInfo` (§2d).
- Bench unit: RSA507A, serial `B010676`, USB `0699:a500`, USB speed 5000 Mb/s, tracking generator and GNSS receiver installed (v1, SoapyRSA).
- **Discovery uses sysfs only** and never loads or calls the vendor library. It lists every entry of `DiscoveryContext::usb` that is an RSA, in the order given, one per serial: `Found{address "rsa:<serial>", label "Tektronix <product> <serial>", serial <USB serial>, in_use}`. `in_use` is true when the address is in `DiscoveryContext::open` or
  when this process holds the claim of §2d for that serial (in any phase). A configured `rsa:<serial>` is listed only when sysfs shows that serial as an RSA, and is not listed twice. A unit held by another process is listed with `in_use` false. The vendor `DEVICE_Search` is not known to be safe while a connection exists (v1, SoapyRSA `Holder`), so only `open_rsa` calls it, only while the process holds no connection.
- Address: `rsa:<serial>`, e.g. `rsa:B010676`. The plugin defines no address options; `open` returns `Error{Code::invalid_argument}` naming the first option of an address that has any.
- One analyzer per process: the library has one global connection (header: `DEVICE_Connect` has no handle). A second `open` in the process, for any serial, returns `Error{Code::busy}` naming the open
  serial. Another process that holds the unit gets "Failure to claim Tektronix USB interface" (SoapyRSA `user_guide.md`).
- Vendor prerequisites (notes; present on the bench): `/etc/cyusb.conf` and a udev rule for vendor `0699` (`MODE="0666"`, `power/autosuspend` -1), a USB 3.0 port.

## 2. Vendor library and API

### 2a. Loading (zero configuration)

- `library_candidates()` returns, in this order: `libRSA_API.so` (the loader's search) and `/usr/local/lib/libRSA_API.so` (the bench has a symlink there to
  `/usr/local/lib/rsa_api-1.0.0014/libRSA_API.so`). No environment variable, setting or copy step selects the library.
- Loading a candidate (v1 `open_library`, SoapyRSA `library.cpp`), in this order: `setenv("LIBUSB_DEBUG","0",0)`; `dlopen("libstdc++.so.6", RTLD_NOW|RTLD_GLOBAL)`; `dlopen("libusb-1.0.so.0", RTLD_NOW|RTLD_GLOBAL)` (both results
  ignored); `dlopen(<folder of the candidate, empty for a bare name> + "libcyusb_shared.so", RTLD_NOW|RTLD_GLOBAL)` (failure ends this candidate); `dlopen(candidate, RTLD_NOW|RTLD_LOCAL|RTLD_DEEPBIND)`, without `RTLD_DEEPBIND` when
  built with `__SANITIZE_ADDRESS__` or `__SANITIZE_THREAD__`. Then every member of `Api` is resolved with `dlsym`; the first missing name ends the candidate. Handles are never closed.
- The first candidate that loads wins. If none does: `Error{Code::unsupported}` "cannot load the Tektronix RSA API (<error of each candidate, separated by "; ">): install it from tek.com". The library
  is loaded by the first `open`, never by the module or by discovery.
- **Version rule.** `open_rsa` calls `DEVICE_GetAPIVersion` first (buffer `DEVINFO_MAX_STRLEN` = 100 chars, header). The exact string `2.0.0096` returns `Error{Code::unsupported}` "RSA API 2.0.0096 is not supported" (it delivers every IQ block twice, so the rule guards the later IQ step; SoapyRSA `rsa507a.md` version table, `src/rsa_api.cpp:44`, v1 `instruments.md`); every other version is accepted. Checked and working: 1.0.0014 (Linux; the bench), 3.23.0022 and 5.6.0295 (Windows) (SoapyRSA `rsa507a.md` version table).

### 2b. The `Api` seam

The plugin calls the vendor library only through `struct Api`, plain function pointers for exactly the functions below, in `plugins/rsa/src/include/rfbench/plugins/rsa/rsa_api.hpp` (namespace `rfbench::plugins::rsa::vendor`, written
from the header with its names, enum values and C layout; `static_assert`s check the layout). Production fills it with `dlsym`; unit tests fill it with a scripted fake (`tests/fake_rsa.hpp`: script,
state and an ordered call log, mutex-protected, in a global that each test resets). Every interval of the plugin (status poll, the 10 min timeout, the 250 ms report) uses the injected clock.

The fake: each Get/Set pair is one state field; `SPECTRUM_GetSettings` gives `actualStart`/`actualStop` = center ∓ span/2 and `actualRBW` = `rbw` unless a test scripts `coerce(rbw → x)`; `fail(function, status, nth = 1)` queues a status for that function's nth call;
`SPECTRUM_WaitForTraceReady` turns ready after N scripted calls and advances the `ManualClock` by `timeoutMsec`; `SPECTRUM_GetTrace` returns scripted levels (`traceLength` points by default); `TRKGEN_SetOutputLevel` returns 3004 while the generator is off (SoapyRSA `rsa507a.md`); `gate(function)` makes the next calls of that function block until `release(function)` (used with `DEVICE_Disconnect`). The X-macro example is SoapyRSA
`src/include_private/soapy_rsa_private/rsa_api_functions.hpp` and `rsa_api_declarations.hpp`.

54 members, one X-macro `RFBENCH_RSA_FUNCTIONS(X)` that defines the struct and `resolve_api` (a function that a later step needs is added there and to the fake); all return `vendor::ReturnStatus` (enum : int, `noError` 0) except `DEVICE_GetErrorString`:
- device: `DEVICE_GetErrorString`, `GetAPIVersion(char *)`, `Search(int *n, int ids[20], char serial[20][100], char type[20][20])`, `Connect(int)`, `Disconnect`, `GetInfo(DEVICE_INFO *)`, `Run`, `Stop`, `GetOverTemperatureStatus(bool *)`;
- `ALIGN_GetWarmupStatus(bool *)`, `ALIGN_GetAlignmentNeeded(bool *)` (never `ALIGN_RunAlignment`);
- `CONFIG_`: `Preset`, `GetMinCenterFreq`, `GetMaxCenterFreq`, `Set`/`GetCenterFreq`, `Set`/`GetReferenceLevel`, `Set`/`GetRFPreampEnable`, `Set`/`GetAutoAttenuationEnable`, `Set`/`GetRFAttenuator`
  (negative dB, 0 to −51), `SetFrequencyReferenceSource`;
- `SPECTRUM_`: `SetEnable`, `SetDefault`, `Set`/`GetSettings(Spectrum_Settings)` (set by value), `Set`/`GetTraceType(trace, enable, detector)`, `GetLimits`, `AcquireTrace`, `WaitForTraceReady(int
  timeoutMsec, bool *ready)` (ready false on a timeout, no error), `GetTrace(trace, maxPoints, float *, int *outPoints)`, `GetTraceInfo`;
- `TRIG_` (Q7h): `Set`/`GetTriggerMode(TriggerMode *)`, `Set`/`GetTriggerSource(TriggerSource *)`, `Set`/`GetTriggerTransition(TriggerTransition *)`,
  `Set`/`GetIFPowerTriggerLevel(double *)`, `Set`/`GetTriggerPositionPercent(double *)`. `TRIG_SetTriggerTime`, `TRIG_GetTriggerTime` and `TRIG_ForceTrigger` are **not members**:
  the device model's trigger set (device model §5 Trigger) names no shared id for a scheduled time trigger or a forced trigger — the time trigger belongs to the IQ/DPX
  acquisitions (Q7j/Q10), and a forced trigger is an action no definition carries yet (§4).
- `TRKGEN_`: `GetHwInstalled`, `Set`/`GetEnable`, `Set`/`GetOutputLevel`;
- `GNSS_`: `GetHwInstalled`, `SetAntennaPower`, `GetAntennaPower` (the antenna power is read-only in P10a; `SetAntennaPower` is never called).

`ALIGN_RunAlignment` and `DEVICE_Reset` are not members, so no code can call them. The vendor structs and their enums are those of the header, written with its names: `Spectrum_Settings` (96 bytes; `span, rbw, enableVBW, vbw, traceLength, window, verticalUnit` and the `actual*` read-backs),
`Spectrum_Limits` (56), `Spectrum_TraceInfo` (16: `timestamp`, `acqDataStatus`), `DEVICE_INFO` (600: six `char[100]`: `nomenclature, serialNum, apiVersion, fwVersion, fpgaVersion, hwVersion`),
and the three trigger enums (Q7h): `TriggerMode` (`freeRun` 0, `triggered` 1), `TriggerSource` (`TriggerSourceExternal` 0, `TriggerSourceIFPowerLevel` 1, `TriggerSourceTime` 2) and `TriggerTransition` (`TriggerTransitionLH` 1, `TriggerTransitionHL` 2, `TriggerTransitionEither` 3). `acqDataStatus` bits: `ADC_OVERRANGE 0x1`, `REF_OSC_UNLOCK 0x2`, `LOW_SUPPLY_VOLTAGE 0x10`, `ADC_DATA_LOST 0x20`; others are ignored.

Public functions of `plugins/rsa/src/include/rfbench/plugins/rsa/rsa_device.hpp`, like `open_tinysa`: `library_candidates()` (§2a); `resolve_api(std::function<void *(char const *)> find_symbol)` (names the first missing function); `load_vendor_library(candidates)` (§2a); `claimed_serial()` (`std::optional<std::string>`, the serial of the process-wide claim); `wait_until_released(std::chrono::milliseconds)` (true when no claim exists, i.e. the disconnect has ended; the timeout is real time);
```cpp
device::Result<std::unique_ptr<device::Device>> open_rsa(Api api, std::string_view serial, device::Host &host,
                                                         device::Progress &progress, device::Clock const &clock);
class RsaDriver final : public device::Driver {   // name "rsa"
public:
  explicit RsaDriver(std::move_only_function<device::Result<Api>()> loader = [] { return load_vendor_library(library_candidates()); },
                     std::function<std::vector<transport::UsbDevice>()> list_usb = transport::list_usb_devices);
};
```
`open_rsa` takes the serial (it selects the unit) and a clock (the tests control the estimates of §2f) in addition to what `open_tinysa` takes; `Api` is kept for the life of the claim (the disconnect thread uses it). `RsaDriver::open` parses the address, checks with `list_usb` (injected, so tests need no attached RSA) that the serial is an RSA (else `invalid_argument`), calls the loader (a successful load is kept for the driver, a failed one is not: the next `open` tries again) and then `open_rsa` with its member `SteadyClock`.

### 2c. Limits

The plugin has no model table: the library reports the limits and the plugin uses them (RSA507A bench: 9 kHz to 7.5 GHz center frequency, span 1 kHz to 7.5 GHz, RBW 10 Hz to 10 MHz, 801 to 64001 points; v1 `instruments.md`, SoapyRSA). Not readable, fixed from SoapyRSA and v1: reference level −130 to +30 dBm, RF attenuator 0 to 51 dB in whole dB, tracking generator level −43 to −3 dBm. Only the RSA507A is supported and tested; a unit without a function (no generator, no GNSS) lacks its parameters through the `*_GetHwInstalled` calls.

### 2d. Open and close

**Process-wide claim.** A static state with a mutex and a condition variable holds `{serial, phase}`, phase `connecting`, `connected` or `disconnecting`, or none. `claimed_serial()`, discovery, `open_rsa` step 1 and `wait_until_released` read it.

`open_rsa` runs, in this order (`ARsaOpensIntoTheAnalyzer` checks the order on the fake):

1. Take the claim: one in phase `connecting` or `connected` gives `Error{Code::busy}`. One in phase `disconnecting`: wait on the claim's condition variable in real-time slices of at most 50 ms, the
   30 s deadline on the injected clock (device_model §8), with `progress.busy_until` extended meanwhile (`now + 10 s`, "waiting for the previous disconnect"), checking `progress.stop_requested()`
   (`Error{Code::cancelled}`); after 30 s `Error{Code::busy}` "the previous disconnect has not finished"; then `not_busy()`. The claim becomes `{serial, connecting}`; every error return releases it.
2. `DEVICE_GetAPIVersion`, version rule of §2a.
3. `DEVICE_Search`: the entry whose serial equals the address serial gives the ID; none: `Error{Code::invalid_argument}` "no RSA with the serial number <s>".
4. `busy_until(now + 10 s, "connecting to the analyzer")`; `DEVICE_Connect(id)` (about 4 s, 7 s the first time in a process; it cannot be interrupted); `not_busy()`. A failure releases the claim and
   maps as §2g. From here every error return runs the close sequence below, and the claim becomes `connected` at the end of the open.
5. `DEVICE_GetInfo`; `serialNum` must equal the address serial, else `Error{Code::device_error}` naming both.
6. `TRKGEN_GetHwInstalled`, `GNSS_GetHwInstalled` (the schema's generator and GNSS rows follow them; `GNSS_SetEnable` is never called).
7. Limits: `CONFIG_GetMinCenterFreq`, `CONFIG_GetMaxCenterFreq`, `SPECTRUM_GetLimits`.
8. The read-back list of §2e, the `DEVICE_GetInfo` strings kept. `Schema::device_label` is `Tektronix <nomenclature> <serial> (firmware <fwVersion>)`. The settings sequence starts at 1.

Every step is a read: the open sends no state-changing call (device model §4) — no `CONFIG_Preset`, no `SPECTRUM_SetDefault`,
no `DEVICE_Stop`, no `CONFIG_SetFrequencyReferenceSource`, no trace setup, no output switched off. The values after the open
are the device's own; the basic hardware tier passes with this open on the bench (2026-12-14). The open leaves
the spectrum's vertical unit as the device holds it and reads it: `unit.power`, the unit of `ref_level` and the unit of the frame channels are the device's.

The plugin keeps a copy only of `continuous` (true), `display.range` (100 dB, a plugin-side value the library has none of, §4), the armed flag, the `SPECTRUM_SetEnable` flag (`false` at open; `SPECTRUM_GetEnable` is not a member of `Api`, so the plugin never asks the library; the header declares it, RSA_API.h:621), the info strings, the generator level (§4, generator rules) and its own `running`/pending state; everything else is read from the library (device model §4.2).

**Open classification (P5z, device model §4: open reads only; close ends the session).** The open reads the identity, the installed functions, the limits and the read-back list of §2e with the library's getters and changes nothing. The bench rules keep the outputs off (hardware_bench.md rules 2 and 6) as rules for tests and agents, not plugin code: the plugin switches no output off, and a generator or GNSS power the device holds is read as its state. `ARsaOpensIntoTheAnalyzer` asserts the exact call list of §2d, which is this classification.

**Close.** The destructor makes no vendor call and has no `Progress`: it moves the claim to `disconnecting` and starts a thread, detached at once (`std::thread(...).detach()`), that runs `DEVICE_Stop` (when `running` — the end of the plugin's own running acquisition), then `DEVICE_Disconnect` (about 4 s the first time in a process, 0.2 s later: SoapyRSA), then sets the phase to none; the phase going to none is the only sign the thread ended. The destructor returns without joining it, so `close` during an acquisition returns within 200 ms (§2f; no call was running, the runner waits for its running call first). A later `open_rsa` waits as in step 1. Close switches no output off (device model §4). The bench (2026-12-14) found the tracking generator off after a `DEVICE_Disconnect` and a new `DEVICE_Connect`, with no `TRKGEN_SetEnable(false)` sent: the library or the instrument resets it, which one is unknown (nothing else watches the RSA's output).

### 2e. Write and read

**Read-back list**, in the order of the schema table (§4): `CONFIG_GetCenterFreq`, `SPECTRUM_GetSettings`, `CONFIG_GetReferenceLevel`, `CONFIG_GetAutoAttenuationEnable`, `CONFIG_GetRFAttenuator`, `CONFIG_GetRFPreampEnable`, `SPECTRUM_GetTraceType(Trace1)`, `SPECTRUM_GetTraceType(Trace2)`, `SPECTRUM_GetTraceType(Trace3)`, `TRIG_GetTriggerMode`, `TRIG_GetTriggerSource`, `TRIG_GetTriggerTransition`, `TRIG_GetIFPowerTriggerLevel`, `TRIG_GetTriggerPositionPercent`, `TRKGEN_GetEnable`, `TRKGEN_GetOutputLevel` (output on only), `DEVICE_GetOverTemperatureStatus`, `ALIGN_GetWarmupStatus`, `ALIGN_GetAlignmentNeeded`, `GNSS_GetAntennaPower`.
Open reads all of it; a write reads the first sixteen entries (everything a write can affect, the generator ones when installed; Q7h added the five trigger Gets and the trace type Gets of traces 2 and 3); `read(ids)` first finishes a pending acquisition (§2f), then calls only the Gets its ids need. A Get that fails with a status of the unavailable set (§2g) is "not on" (`gnss.antenna_power` false); any other failure is an error.

`write(changes)`:

1. The request is validated entry by entry in order against the rules of §4 and the working values (the values read back last, changed by the entries before it). A rejected entry gets `Outcome::rejected`, a message and no vendor call.
2. If any entry remains that needs a vendor call (every entry except `continuous`, `display.range` and a `generator.level` written while the output is off): a pending acquisition and a running device end with `DEVICE_Stop` (the library changes settings only while stopped: SoapyRSA; the pending acquisition is dropped, device model §4.2), `running` becomes false.
3. Calls in request order (device model §4.2), one per entry (`ref_level`, `preamp`, `attenuation.auto`, `attenuation` (`CONFIG_SetRFAttenuator(−n)`), `detector` (`SPECTRUM_SetTraceType(Trace1, true, d)`), the five trigger entries of Q7h (`trigger.mode` → `TRIG_SetTriggerMode`, `trigger.source` → `TRIG_SetTriggerSource`, `trigger.slope` → `TRIG_SetTriggerTransition`, `trigger.level` → `TRIG_SetIFPowerTriggerLevel`, `trigger.position` → `TRIG_SetTriggerPositionPercent`, each with its vendor enum or number) likewise; `trace[2].enabled` and `trace[2].detector` share one `SPECTRUM_SetTraceType(Trace2, enable, detector)`, those of trace 3 one for `Trace3`; `ref_level` is sent to `CONFIG_SetReferenceLevel` in dBm, converted from the unit the working state holds (§4); the generator entries by §4, generator rules), except that the center entries (`sweep.center`, `sweep.start`, `sweep.stop`) share **one** `CONFIG_SetCenterFreq` and the sweep entries (`sweep.start`, `sweep.stop`, `sweep.span`, `rbw`, `sweep.points`, `window`, `vbw`, `vbw.enabled`, `unit.power`) share **one** `SPECTRUM_SetSettings` (the struct from the last `SPECTRUM_GetSettings`; `enableVBW`, `vbw` and `verticalUnit` carry the working values, so a write that names none of them sends the device's own), each at the position of the first of them, with their final working values.
4. The cleanup call of a failed call (`TRKGEN_SetEnable(false)` after a failed level call, §4) is always made; then a status in the disconnected, unsupported or transfer set, or a timeout, ends the write with the mapped `Error`, and any other status makes the entries of that call `rejected` with the vendor text (rejecting set; §2g): `SetSettings` rejects every spectrum entry of the write, except 1101 (only `sweep.points`), 1103 (`sweep.span` and `rbw`), 1104 (the sweep entries `sweep.span`, `sweep.start`, `sweep.stop`). The other calls of the write are still made.
5. Read-back as above. Each accepted entry is `applied` when the read-back equals the request (frequencies within 1e-9 relative, other reals within 1e-6 relative, absolute 1e-9), else `coerced` with the read-back value. `WriteReport::changed` holds every value that differs from before the write (side effects included: `sweep.start`/`stop` after a center write, `attenuation` after a reference level write with the automatic attenuator on). The settings sequence is incremented once when any `shapes_data` value changed. A write that changes the set of enabled traces or the vertical unit rebuilds the schema (the stream's channels, the unit and range of `ref_level`) and reports `schema_changed` (device model §5 Units).

### 2f. Acquire

One acquisition is one `SPECTRUM_AcquireTrace`; `SPECTRUM_GetTrace` is called for every enabled trace after the library reports the trace ready. The library does not wait in `SPECTRUM_AcquireTrace` (v1 polls `SPECTRUM_WaitForTraceReady` after it). A started
acquisition is the **pending acquisition**; a finished one that was read but not yet delivered is the **held frame**.

`acquire(sink)` repeats:

0. A held frame is delivered first with its own `settings_sequence`, `time_start`, grid and provenance.
1. If nothing is pending and `stop_requested()` is not `none`, return `{}`. If nothing is pending, `continuous` is false and the device is not armed: poll the status values (the three `status.*` Gets; polled only in this state, on purpose, as tinySA does) when 10 s have passed since the last poll (no call while an acquisition is pending), report the ones that differ with `Sink::changed(values, settings_sequence)`, and return `{}`.
2. If not enabled: `SPECTRUM_SetEnable(true)`. If not `running`: `DEVICE_Run`, `running` = true.
3. If nothing is pending: take `time_start = system_clock::now()` and `t0 = clock.now()`, call `SPECTRUM_AcquireTrace`, and remember `pending = {t0, time_start, settings_sequence, estimate, grid, provenance}` — `grid` from the last `SPECTRUM_GetSettings` read-back (`actualStartFreq`, `actualStopFreq`, `traceLength`) and `provenance` from the last read-back of every `shapes_data` parameter; a held frame keeps them (device_model §6.2).
4. Wait in slices: `stop_requested()` first (`close` returns `Error{Code::cancelled}` at once; `pause` and `idle` return `{}` with the acquisition still pending, device model §4.5), then `SPECTRUM_WaitForTraceReady(40, &ready)`, so a stop is seen within one slice (≤ 40 ms plus the call). Whenever 250 ms have passed since the last report, `report(min(0.99, (clock.now() − t0) / estimate), "acquiring")`. `ready` false is no error.
   With `trigger.mode` `normal` (`triggered`) a wait that is still not ready after the estimate and at least 1 s since `acquire` entered is a **trigger wait**: the device stays responsive, so `acquire` polls the status values that are due (step 1's poll) and returns `{}` with the acquisition still pending, and the next call waits for it again (device model §4.5: a device that waits for a trigger while it stays responsive delivers no frames). The 10 min limit below therefore never ends a trigger wait.
   A wait that passes 10 min returns `Error{Code::timeout}` and keeps the acquisition pending: `acquire` aborts nothing (device model §4.5), the next `acquire` or `read` waits again (v1 `instruments.md` leaves the acquisition running for the next call on a timeout), and a write ends it (§2e step 2).
5. When ready: the duration `clock.now() − t0` is measured and stored with the settings sequence; `SPECTRUM_GetTrace(trace, points, buffer, &out)` for trace 1 and then each enabled trace in order (a disabled trace is never read, §3), where `points` is the `traceLength` stored in `pending` and `out` must equal it (else `Error{Code::device_error}` "RSA SPECTRUM_GetTrace returned <out> points, not <points>"); `SPECTRUM_GetTraceInfo`; `time = system_clock::now()`. `sink.frame(frame)`; if `continuous` is false the armed flag is cleared.

**Estimate.** The first acquisition after a settings sequence change expects `1 s + 3 s × span / 1 GHz` — a margin over the v1 `instruments.md` measurements (1 s for 100 MHz, 3 s for 1 GHz, 8 s for 3 GHz; the notes: slower than 1 GHz/s above 3 GHz). Later ones with the same settings sequence expect the last duration plus 20 %.

**Busy rule.** `acquire` never calls `busy_until`: it returns within one slice of a stop request. A pending acquisition makes the library busy; until §5 measures whether the Gets block, the plugin makes no call except `SPECTRUM_WaitForTraceReady`, `SPECTRUM_GetTrace`, `SPECTRUM_GetTraceInfo` and `DEVICE_Stop` while one is pending. `read` and `run` therefore finish a pending acquisition first, as tinysa.md §2b does — except with `trigger.mode` `normal`, where the trigger may never come: they end the pending acquisition with `DEVICE_Stop` instead (no frame), and the next `acquire` arms a new one: on entry at time `e`, when `t0 + estimate − e` exceeds 2 s the call makes `busy_until(t0 + estimate, "waiting for an acquisition")`; when the wait passes `max(t0 + estimate, e + 2 s)` it calls `busy_until` again with an end `now + 0.5 × (now − t0)`, each time that is passed; the wait uses the slices of step 4, returns `Error{Code::cancelled}` on `close` and past 10 min ends as step 4 does.
When the trace is read, `not_busy()` is called if `busy_until` was, and the frame is the held frame. `write` does not wait: it aborts (§2e step 2). Only open step 1 and 4 call `busy_until` otherwise (§2d).

**Frame.** `stream` "spectrum"; `x` = `Axis{Grid{actualStartFreq, actualStopFreq, points}, "Hz"}` and `provenance` = every `shapes_data` parameter (§4), both as stored in `pending` at step 3; one channel `trace[1]` and one for each enabled trace of 2 and 3, in order, each a `std::vector<float>` of `points` values read from its own `SPECTRUM_GetTrace`, unit the symbol of the vertical unit (`dBm`, `W`, `V`, `A`, `dBmV`), the enabled traces and the unit as stored in `pending` at step 3; `time_start`, `time` as in steps 3 and 5; `device_sweep_count` empty; `info`: `acq_status` (int64, `acqDataStatus` masked with 0x33); `complete` true; `gap` = `ADC_DATA_LOST`; `overload` = `ADC_OVERRANGE`; `uncalibrated` = `REF_OSC_UNLOCK`;
`LOW_SUPPLY_VOLTAGE` is only in `info.acq_status` and logged once per open (`Level::warning`). The alignment state is the value `status.alignment_needed`, not a frame flag.

**Single sweep.** `run("single_sweep")` is `cancellable` and not `long_running`: it finishes a pending acquisition as `read` does (the busy rule's wait, `Error{Code::cancelled}` on `cancel` or `close`, device model §4.4), then arms one acquisition and returns an empty `Values`; with `continuous` true it does nothing.

### 2g. Errors

`Error::message` is `RSA <function> failed: <DEVICE_GetErrorString text> (<code>)`, with `Error::id` set when the call belongs to one parameter. Inside `write`, only the disconnected, unsupported,
transfer and timeout sets end the write with the mapped `Error`; every other status rejects the entries of its call (§2e step 4).

| Set | Vendor status | Result |
| --- | --- | --- |
| disconnected set | 101 `errorNotConnected`, 3101–3104, 3106 (`errorDisconnected*`) | `Error{Code::disconnected}` (the runner closes the device) |
| unsupported set | 102 `errorIncompatibleFirmware`, 3105 `errorOperationNotSupportedInSimMode` | `Error{Code::unsupported}` |
| timeout | 3001 `errorTimeout` | `Error{Code::timeout}` |
| transfer | 3002 `errorTransfer` | `Error{Code::io_error}` |
| rejecting set | 302 `errorParameter`, 1101 `errorParameterTraceLength`, 1103 `errorSpanIsLessThanRBW`, 1104 `errorFrequencyOutOfRange` | inside `write`: the entries of §2e step 4 are `rejected`; elsewhere `Error{Code::invalid_argument}` |
| unavailable set | 106 `errorGNSSNotInstalled`, 107 `errorGNSSNotEnabled` | from the GNSS calls: "not on", no error; elsewhere `device_error` |
| other | 103–105, 201–208, 301, 303, 1102, 3004, ... | `Error{Code::device_error}`; inside `write`: rejected with the vendor text (§2e step 4) |

### Never call

`TRKGEN_SetEnable(true)` and `TRKGEN_SetOutputLevel` other than by the generator rules of §4 (an RF output; at the bench it goes through 30 dB into the unit's own input, [bench rules](../development/hardware_bench.md)), `GNSS_SetAntennaPower(true)` (bias voltage; bench rule 6), `CONFIG_SetFrequencyReferenceSource(FRS_GNSS)` (it runs the GNSS receiver, SoapyRSA `user_guide.md`) and `DEVICE_Search` while the process holds a connection.

### 2h. Commands per frame and per write (P5e audit)

The RSA was not attached during P5e; this audit reads the plugin's code and its unit tests only.

| | Per frame (`acquire`) | Per write |
| --- | --- | --- |
| Calls | `SPECTRUM_AcquireTrace` once, `SPECTRUM_WaitForTraceReady` in slices of at most 40 ms until ready (every slice is the stop check), `SPECTRUM_GetTrace` once per enabled trace, `SPECTRUM_GetTraceInfo` once — plus `SPECTRUM_SetEnable(true)` and `DEVICE_Run` once when the device is not enabled or not running (§2f step 2) | `DEVICE_Stop` when an entry needs a vendor call and an acquisition is pending or the device runs, then one Set per entry (the sweep entries share one `SPECTRUM_SetSettings`; the five trigger entries of Q7h are one `TRIG_Set…` each), then the read-back Gets of the first sixteen entries (§2e) |
| Audit | Every call is needed: no query answers a value the plugin already knows, no two calls combine (the vendor API has no bulk read), and the transfer is binary by nature (float arrays). | Unchanged; every Get reads back a value the write may have moved (§2e step 5) |

## 3. Quirks

- `Spectrum_Settings.actualVBW` reads 0 even with the VBW enabled and working (bench 2026-12-14): `vbw` is read from `Spectrum_Settings.vbw`.
- A disabled trace's `SPECTRUM_GetTrace` returns status 0 and zeros (bench 2026-12-14): the plugin never reads or delivers a disabled trace.
- The reference level (`CONFIG_GetReferenceLevel`, `CONFIG_SetReferenceLevel`) is in dBm whatever the vertical unit; the plugin converts it at 50 Ω (§4). The trace values follow the unit (bench 2026-12-14, 1 GHz, RBW 100 kHz, noise: dBm −83.5, W 4.3e-12, V 1.4e-5, A 2.9e-7, dBmV −36.8 = dBm + 46.99).
- The open runs no preset (P5z); `ALIGN_RunAlignment` stays never run. `CONFIG_Preset` after connecting is the documented safe alternative to it (SoapyRSA `rsa507a.md`), and the plugin may use it once the persistence question is answered on hardware (§2d).
- Notes 1.0.0014 say "no support for GNSS, Audio, Power, Ref Time", yet the `GNSS_*` functions work on it (SoapyRSA, v1). Repeated connect and disconnect over more than 2 hours ends in a segmentation fault (notes 1.0.0014): one connect per `open`.
- The library can hang and ignore SIGTERM; later starts fail to claim the interface until the process is killed with SIGKILL (SoapyRSA `user_guide.md`): a hardware test that hangs is stopped with SIGKILL, by PID.
- The preamp lowers the noise floor by about 20 dB, the reference level alone barely moves it, below −50 dBm reference level the floor stops falling with the preamp, the attenuator changes it by 1 to 2 dB (SoapyRSA): said in the parameter descriptions.

## 4. Schema

Step P10a implements the rows marked **P10a**; the rest is listed so coverage is visible. Vendor calls are shown without the `vendor::` prefix. Ranges "from the library" are read at open and are the
plugin's `ranges`; a write outside a range is `coerced` to the nearest limit and the result carries the value applied (device model §4.2), while a value of a wrong type is rejected. `sweep.points` keeps its
exception for oddness: the library's status 1101 decides it.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`; `iq`, `dpx` later | r in P10a | yes | `device.mode` | constant / — | P10a (read-only) |
| `sweep.center` | real, Hz | min to max center from the library (9 kHz to 7.5 GHz) | rw | yes | `spectrum.center` | `CONFIG_GetCenterFreq` / `CONFIG_SetCenterFreq` | P10a |
| `sweep.start`, `sweep.stop` | real, Hz | [max(0, min center − max span / 2), max center + max span / 2] | rw | yes | `spectrum.start`/`stop` | `actualStartFreq`/`actualStopFreq` / a write sets center and span | P10a |
| `sweep.span` | real, Hz | `minSpan` to `maxSpan` | rw | yes | `spectrum.span` | `actualStopFreq − actualStartFreq` (agrees with start/stop) / `SPECTRUM_SetSettings` `span` | P10a |
| `sweep.points` | integer | `minTraceLength` to `maxTraceLength` (801–64001), coerced to the nearest limit outside (device model §4.2); odd only: not pre-checked, the library decides (status 1101) | rw | yes | `spectrum.points` | `traceLength` | P10a |
| `rbw` | real, Hz, log scale | `minRBW` to `maxRBW` (10 Hz–10 MHz); the library rounds | rw | yes | `spectrum.rbw` | `actualRBW` / `rbw` | P10a |
| `window` | choice | `kaiser`, `mil_6db`, `blackman_harris`, `rectangle`, `flat_top`, `hann` | rw | yes | | `window` / `window`; the RBW is that of this window | P10a |
| `unit.power` | choice | `dBm`, `W`, `V`, `A`, `dBmV` (ids, labels and `tag_value`s are the unit symbols; vendor `SpectrumVerticalUnit_dBm`, `_Watt`, `_Volt`, `_Amp`, `_dBmV`) | rw | yes | `spectrum.level_unit` | `Spectrum_Settings.verticalUnit` / the shared `SPECTRUM_SetSettings`; a change of unit is a schema change | Q7h (bench 2026-12-14) |
| `ref_level` | real, the selected unit (dBm by default) | −130 to +30 dBm in the selected unit (W, V, A: positive; dBmV: dBm + 46.99) | rw | yes | `spectrum.ref_level` | `CONFIG_GetReferenceLevel` converted to the unit / `CONFIG_SetReferenceLevel` in dBm; a write in W, V or A that is not above 0 is rejected | P10a, P5t-r1, Q7h |
| `display.range` | real, dB | 10 to 200 (plugin-side, default 100) | rw | no | `spectrum.display_range` | plugin copy / plugin copy; no vendor call | P5f |
| `attenuation.auto` | boolean | | rw | yes | | `CONFIG_GetAutoAttenuationEnable` / `CONFIG_SetAutoAttenuationEnable`; `auto_of` of `attenuation` | P10a |
| `attenuation` | real, dB | 0–51, step 1 | rw | yes | `spectrum.attenuation` | `CONFIG_GetRFAttenuator` (negated, rounded) / `CONFIG_SetRFAttenuator(−n)`; a write while `attenuation.auto` is true (after the earlier entries of the write) is rejected: "switch off attenuation.auto first" | P10a |
| `preamp` | boolean | | rw | yes | `spectrum.preamp` | `CONFIG_GetRFPreampEnable` / `CONFIG_SetRFPreampEnable`; about −20 dB noise floor | P10a |
| `detector` | choice | `peak` (`PosPeak`), `neg_peak` (`NegPeak`), `rms` (`AverageVRMS`), `sample` (`Sample`); `tag_value` the same | rw | yes | `spectrum.detector` | `SPECTRUM_GetTraceType(Trace1)` / `SPECTRUM_SetTraceType(Trace1, true, d)`; default `peak` | P10a, P5t-r1 |
| `trigger.mode` | choice | `auto` (`freeRun`), `normal` (`triggered`) — the shared ids of device model §5 Trigger; the library has no `single` | rw | yes | `spectrum.trigger` | `TRIG_GetTriggerMode` / `TRIG_SetTriggerMode` | Q7h (bench 2026-12-14, §5) |
| `trigger.source` | choice | `external` (`TriggerSourceExternal`), `video` (`TriggerSourceIFPowerLevel`), `time` (`TriggerSourceTime`, `tag_value` `vendor:time`) | rw | yes | `spectrum.trigger` | `TRIG_GetTriggerSource` / `TRIG_SetTriggerSource` | Q7h (bench 2026-12-14) |
| `trigger.slope` | choice | `rising` (`TriggerTransitionLH`), `falling` (`TriggerTransitionHL`), `either` (`TriggerTransitionEither`, `tag_value` `vendor:either`) | rw | yes | `spectrum.trigger` | `TRIG_GetTriggerTransition` / `TRIG_SetTriggerTransition` | Q7h (bench 2026-12-14) |
| `trigger.level` | real, dBm | the IF power trigger level; the library reports no range and the programming reference was not read in full, so the parameter carries none and a write is sent as the device takes it | rw | yes | `spectrum.trigger` | `TRIG_GetIFPowerTriggerLevel` / `TRIG_SetIFPowerTriggerLevel` | Q7h (bench 2026-12-14) |
| `trigger.position` | real, % | where in the acquired record the trigger point sits, in percent; the range 0–100 is the plugin's, from the API's percent naming (the library reports no range); a written value outside it is `coerced` to the nearest limit before the call, as every ranged row does (device model §4.2) | rw | yes | `spectrum.trigger` | `TRIG_GetTriggerPositionPercent` / `TRIG_SetTriggerPositionPercent` | Q7h (bench 2026-12-14) |
| `generator.output` | boolean | present when `TRKGEN_GetHwInstalled`; the value is the device's, read at open (§2d) | rw | yes | `generator.output` | `TRKGEN_GetEnable` / `TRKGEN_SetEnable` | P10a |
| `generator.level` | real, dBm | no lower limit: levels below −43 are sent and reported `coerced` (the library clamps them; SoapyRSA `rsa507a.md:29`); a level above the hardware maximum −3 is sent as the device takes it (P5z); present when `TRKGEN_GetHwInstalled` | rw | yes | `generator.level` | output on: `TRKGEN_GetOutputLevel`; off: the plugin copy (`std::monostate` until written) / `TRKGEN_SetOutputLevel` | P10a |
| `continuous` | boolean, default true | | rw | no | `spectrum.continuous` | plugin copy; false: `acquire` acquires only when armed | P10a |
| action `single_sweep` | | | | | `spectrum.single_sweep` | arms one acquisition (§2f), `cancellable` | P10a |
| stream `spectrum` | trace; channels `trace[1]` and each enabled trace of 2 and 3, in the selected unit vs Hz | | | | | `SPECTRUM_AcquireTrace`, `SPECTRUM_GetTrace` | P10a |
| `info.model`, `info.serial`, `info.firmware`, `info.fpga`, `info.hardware`, `info.api_version` | text | | r | no | | `DEVICE_GetInfo` at open | P10a |
| `status.over_temperature`, `status.warmed_up`, `status.alignment_needed` | boolean | the library gives no temperature in degrees | r | no | | `DEVICE_GetOverTemperatureStatus`, `ALIGN_GetWarmupStatus`, `ALIGN_GetAlignmentNeeded` | P10a |
| `gnss.antenna_power` | boolean | present when `GNSS_GetHwInstalled`; never writable | r | no | | `GNSS_GetAntennaPower` (unavailable set: false) | P10a (read-only) |
| `vbw` | real, Hz, log scale | `minVBW` to `maxVBW` from `Spectrum_Limits`, coerced outside | rw | yes | `spectrum.vbw` | `Spectrum_Settings.vbw` (not `actualVBW`, §3) / the shared `SPECTRUM_SetSettings` | Q7h (bench 2026-12-14) |
| `vbw.enabled` | boolean | the RSA has no automatic VBW | rw | yes | | `Spectrum_Settings.enableVBW` / the shared `SPECTRUM_SetSettings` | Q7h (bench 2026-12-14) |
| `trace[2].enabled`, `trace[3].enabled` | boolean | adds the channel `trace[2]`/`trace[3]` to the stream; a write that changes which traces are enabled is a schema change (`schema_changed`) | rw | yes | | `SPECTRUM_GetTraceType` / `SPECTRUM_SetTraceType(Trace2/3, enable, detector)` | Q7h (bench 2026-12-14, trace 2) |
| `trace[2].detector`, `trace[3].detector` | choice | the choices of `detector` (`tag_value` the same), untagged; `detector` stays trace 1's | rw | yes | | `SPECTRUM_GetTraceType` / `SPECTRUM_SetTraceType(Trace2/3, enable, detector)` | Q7h (bench 2026-12-14, trace 2) |
| `reference.source` | choice | `internal`, `external` (10 MHz input); `gnss` later | rw | yes | | `CONFIG_GetFrequencyReferenceSource` / `CONFIG_SetFrequencyReferenceSource` | later |
| `power.external`, `battery.present`, `battery.level`, `battery.charging`, `battery.over_temperature`, `battery.hardware_error` | boolean / real % | | r | no | | `POWER_GetStatus` (3501, 3502 and 3601–3603 give no value) | later |
| `generator.frequency` | real, Hz | equals `sweep.center` (the API has no generator frequency; the generator follows the center); present when `TRKGEN_GetHwInstalled` | r | yes | `generator.frequency` | `CONFIG_GetCenterFreq` | Q7h |
| `enbw_ratio`, `sweep_time` | real | the sources give no ENBW per window and the library has no sweep time | r | no | `spectrum.enbw_ratio`, `spectrum.sweep_time` | — | later (not in the API) |
| `rbw.auto` | | the API has no automatic RBW | | | | — | not offered |
| `TRIG_SetTriggerTime`, `TRIG_GetTriggerTime`, `TRIG_ForceTrigger` | | not members of `Api` (§2b) | | | | the device model's trigger set names no shared id for a scheduled time trigger or a forced trigger; the time trigger belongs to the IQ/DPX acquisitions (Q7j/Q10) | not offered |
| `iq.*`, stream `rx` | | `IQSTREAM_*`: sample rate 56 MS/s / 2^N (N 0–12), bandwidth 5/7 of it, CF32 (SoapyRSA); excludes the spectrum | | | | | later (IQ step; the version rule matters) |
| `dpx.*`, `gnss.enable`, `gnss.system`, `gnss.antenna_power` (write), `time.*`, audio, IF stream | | `DPX_*`, `GNSS_*`, `REFTIME_*`, `AUDIO_*`, `IFSTREAM_*` | | | | | later (the antenna power stays off at the bench) |

Rules of the rows:

- **Sweep entries.** A sweep entry outside its own range is `coerced` to the nearest limit (device model §4.2): the plugin clamps the written value before the window math and the result carries the value applied. The derived window is still checked: a center outside its range or a span outside its range rejects every sweep entry (`sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span`) of that write and sends no sweep call (as tinysa.md). Entries apply in order on the working sweep: `sweep.start` keeps the stop, `sweep.stop` keeps the start, `sweep.center` keeps the span, `sweep.span` keeps the center.
  A `sweep.start` or `sweep.stop` entry that would leave start above stop is `coerced`, not rejected (device model §4.2): the written edge wins and the other edge moves
  toward it as closely as the smallest span the library accepts (`minSpan`) allows; the coerced window is subject to the same center and span range checks, and one
  that falls outside them rejects every sweep entry. The library's own rule for this is unmeasured (not yet measured on the RSA); the plugin applies the
  device-model rule. The entries of a coerced window write are `coerced` with the window the library holds, whatever the read-back equality of §2e step 5 would say.
  A center and span whose start falls below 0 are sent; the read-back decides `applied` or `coerced` (§2e step 5).
- **Generator.** The open switches no output off and the close switches none on (§2d); no code path outside these rules calls `TRKGEN_SetEnable(true)`. `generator.output` true with no level known (the plugin copy is `std::monostate`) is rejected: "set generator.level first". A switch on calls `TRKGEN_SetEnable(true)`, then `TRKGEN_SetOutputLevel(level)`; if the level call fails, `TRKGEN_SetEnable(false)` follows at once and the `generator.level` and any `generator.output` entry of that write are rejected.
  The plugin adds no limit of its own (device model §4.2): the level is sent as the device takes it, and the read-back decides `applied` or `coerced` (§2e step 5). A level above −3 dBm is applied as written — the hardware maximum is the device's rule, and the library's answer is what the write reports. A level written while the output is on calls `TRKGEN_SetOutputLevel`; while it is off it is only kept. The copy follows every successful level write, so after on, −25, off, on the level −25 is used. NaN is rejected; one below −43 dBm is sent and the read-back (the library's clamp) makes it `coerced`.
  The generator is a carrier at the center frequency (measured by `ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel`, §5) and stays on across `DEVICE_Stop` and `DEVICE_Run` (SoapyRSA), so a write of a spectrum setting does not touch it.
- **Read-only values.** A write to a read-only id (`mode`, `info.*`, `status.*`, `gnss.antenna_power`, `generator.frequency`) is `rejected` "read-only".
- **Trigger (Q7h).** The five trigger parameters map the `TRIG_*` API onto the shared ids of device model §5 Trigger;
  every entry is `shapes_data` and its write reads the trigger Gets back (§2e). The trigger gates the swept spectrum: in
  `normal` mode with source `video` (IF power) `SPECTRUM_AcquireTrace` stays not ready until the IF power crosses the
  level (bench 2026-12-14, §5). The IF power is that of the whole acquisition band, so it reads above a tone's level: at
  1 GHz, span 10 MHz, reference level −30 dBm, the noise alone fires up to −50 dBm and a −50 dBm tone up to −45 dBm.
  A trigger wait follows §2f step 4. `TRIG_SetTriggerTime` and `TRIG_ForceTrigger` are not offered (§4 row above).
- **Vertical unit (Q7h).** `unit.power` is sent in `Spectrum_Settings.verticalUnit`; the open leaves the device's unit. The API holds the reference level in dBm, so the plugin converts at 50 Ω: W = 10^((dBm − 30) / 10), V = √(W · 50), A = √(W / 50), dBmV = dBm + 10 log10(50) + 30 (= dBm + 46.9897). The `ref_level` value, its unit string and its range, the unit of the frame channels follow the selected unit, and a unit write is a schema change. A `ref_level` entry is read in the unit the working state holds, i.e. after the `unit.power` entries before it in the same write; it is coerced to −130 to +30 dBm after the conversion. `display.range`, the attenuation and the trigger position stay in dB and %; `trigger.level` stays in dBm.
- **Traces (Q7h).** The three traces share the frame, the grid and the unit. A trace's enabled flag and detector are one vendor call, so `trace[2].enabled` written alone sends the device's detector for it.
- **Settings sequence.** One increment per `write` that changed any `shapes_data` value, as read back.
- **Zero span (not offered; how the IQ step would).** The spectrum API has no zero span: `minSpan` is 1 kHz (§2c) and the library carries no sweep time (the `sweep_time` row above is read-only, "not in the API"), so `spectrum.span` 0 has no value here and the spectrum frame stays `Hz`. The RSA would offer zero span the way device model §6 describes for a plugin without a native one — from its IQ block (`iq.*`, stream `rx`, the `IQSTREAM_*` row above): the receiver tunes to the center, the level is filtered to the RBW, and the power envelope over the sweep time is decimated to the points by the detector into a trace frame whose `x` is `Grid{0, sweep_time, points}` in `s`. That needs the IQ step (which excludes the spectrum, so the two would be modes) and a writable `sweep_time`; until then the row stays as it is. The RSA is not attached to the bench, so nothing here is measured.

## 5. Tests

- Unit tests (`rfbench_ut_rsa`, suite `Rsa`) run on the scripted fake of `Api` (§2b) through `RsaDriver` with an injected `list_usb`: statuses and values are scripted and every call is logged with its arguments. The fixture's teardown calls `wait_until_released(5 s)` before it resets the fake.
- Hardware tests (`rfbench_hw_rsa`, suite `RsaHardware`, `TIMEOUT 120`; labels `hardware` for the basic tier and `hardware_rf` for the advanced one, plan P5h2; skipped unless `RFBENCH_HARDWARE=1`, failing when the library cannot be loaded; a test whose RSA is not found skips with a message naming it (plan P5h); opening costs 10 to 15 s) use `load_vendor_library` wrapped in a **bench guard**: a copy of `Api` that wraps and logs only `TRKGEN_SetEnable`, `TRKGEN_SetOutputLevel`, `GNSS_SetAntennaPower`, `DEVICE_Stop` and `DEVICE_Disconnect`, and refuses (status 302 `errorParameter`, recorded) any `TRKGEN_SetOutputLevel` above −20 dBm and `GNSS_SetAntennaPower(true)`.
  The fixture's teardown (also on failure) writes `generator.output` false, closes the device, waits with `wait_until_released(30 s)` and fails the test when the guard recorded a refusal. The generator is switched on only inside a scope guard that switches it off; a test that kills the process leaves it on until the next fixture's teardown writes `generator.output` false (§2d).
- The bench ([bench rules](../development/hardware_bench.md)): the generator output goes through a 30 dB attenuator into the RF input; no antenna; the GNSS antenna power stays off. The generator at −20 dBm gives a response of about −50 dBm. Between `TRKGEN_SetEnable(true)` and `TRKGEN_SetOutputLevel` the generator outputs its stored level, at most −3 dBm, above the −20 dBm test limit; the input then sees at most −33 dBm, inside the −10 dBm rule (bench rules). Close leaves this transient as it is (it switches no output off, §2d); the fixture's teardown writes `generator.output` false through the plugin.

### Unit tests

- `TheRsaModuleLoads`.
- `ARsaIsDiscoveredByVendorAndProductString` (the identity rules of §1: `0699:a500` `RSA507A` `B010676` listed as `rsa:B010676` with label `Tektronix RSA507A B010676`; other vendor, other product, empty serial not listed; a serial twice or configured and found listed once; a configured serial that sysfs does not show as an RSA not listed).
- `ARsaInUseFollowsTheContextAndEveryClaimPhase`.
- `ARsaDiscoveryCallsNoVendorFunctionAndNeverLoadsTheLibrary`.
- `ARsaMissingLibraryIsUnsupportedAndNamesEveryCandidate` (also a missing function named; the driver keeps a successful load).
- `ARsaRefusesLibraryVersion2_0_0096`.
- `ARsaOpensIntoTheAnalyzer` (call order of §2d — reads only, P5z; the trace type of each of the three traces — device label, settings sequence 1).
- `ARsaOpenSwitchesNoOutputOff` (generator and GNSS power scripted on: the open reads them and switches nothing; the old "stays on fails the open" check is gone, P5z).
- `ARsaWithoutGeneratorAndGnssOpensWithoutTheirCallsAndRows`.
- `ARsaSecondOpenIsBusyAndNamesTheOpenSerial`.
- `ARsaFailedOpenReleasesTheClaimAndDisconnectsWhenItCameAfterTheConnect` (unknown serial, info serial differs, address with an option).
- `ARsaOpenReportsBusyForTheConnectAndTheWaitForThePreviousDisconnect` (gated `DEVICE_Disconnect` with `gate`/`release`; `cancelled` on stop; `busy` after 30 s).
- `ARsaCloseReturnsBeforeTheDisconnectEndsAndRunsStopDisconnectOnTheThread` (gated `DEVICE_Disconnect`: `close` returns while it blocks; the thread's calls are `DEVICE_Stop` (when running) and `DEVICE_Disconnect` — no generator call, P5z; `release` lets the thread end).
- `ARsaWritesAndReadsBackEveryParameter` (one table: id, value, logged call, read-back; a coerced RBW; `sweep.span` as stop − start).
- `ARsaWritesAndReadsBackTheTrigger` (Q7h, on the fake: each of the five entries with its vendor enum or number in the
  logged call; the read-back equals the request — `applied`; a `trigger.position` outside 0–100 is `coerced` to the
  nearest limit and the call carries the limit; the choice ids map back from the vendor values, `time` and `either`
  with their `vendor:` `tag_value`s; an unknown choice is `rejected` without a call; the write stops a pending
  acquisition like any other vendor-call entry (§2e step 2); the five Gets join the write's read-back and `read(ids)`).
- `ARsaWritesAndReadsBackTheVbw` (Q7h: `vbw` and `vbw.enabled` in the one `SPECTRUM_SetSettings`; the read-back is `Spectrum_Settings.vbw` while the fake's `actualVBW` reads 0; `vbw` outside `minVBW`..`maxVBW` is `coerced`; a wrong type or NaN is `rejected` without a call).
- `ARsaTracesTwoAndThreeAreSchemaChangesAndFramesCarryTheEnabledOnes` (Q7h: one `SPECTRUM_SetTraceType` per trace; a detector write is no schema change; enabling or disabling a trace is, and the stream's channels follow; a frame carries trace 1 and the enabled traces in order, each read by its own `SPECTRUM_GetTrace` with different data per trace; a disabled trace is never read).
- `ARsaUnitPowerSendsTheVendorUnitConvertsTheReferenceLevelAndLabelsTheFrame` (Q7h: for each of the five units the `SPECTRUM_SetSettings` unit, the schema change, `ref_level` read back in the unit at 0 dBm and written in the unit with the dBm the library gets, the unit and range strings of the schema, the frame channel unit and the provenance; the same unit again is no schema change; a linear `ref_level` at or below 0 is rejected without a call; a unit and a level in one write; an unknown unit rejected).
- `ARsaGeneratorFrequencyFollowsTheCenterAndIsAbsentWithoutAGenerator` (Q7h: the read-only value equals `sweep.center`; tag, unit, access; a write is rejected; no row without a generator).
- `ARsaSweepEntriesApplyInOrderAndAnInvalidOneRejectsAllWithoutACall` (a center and span whose start falls below 0 are sent; a derived window whose center or span falls outside the library's ranges, and a non-finite entry, reject every sweep entry without a call).
- `ARsaCoercesNumbersOutsideTheirRanges` (P5u: a `sweep.span`, `sweep.center`, `sweep.start`, `rbw`, `ref_level` and `display.range` write outside its range is `coerced` to the nearest limit and carries the value applied, device model §4.2).
- `ARsaCoercesAWindowWithStartAboveStop` (a `sweep.start` above `sweep.stop` and a `sweep.stop` below `sweep.start` are `coerced`: the written edge wins, the other edge moves to it, the span is `minSpan`; the sweep call is sent; a coerced window whose center or span falls outside the library's ranges rejects every sweep entry).
- `ARsaWritesDisplayRangeWithoutAVendorCall` (the default 100; a write of 50 is `applied` and makes no vendor call; a value outside 10–200 is `coerced` to the limit).
- `ARsaAttenuationWhileAutoIsRejectedAndAfterSwitchingItOffInTheSameWriteIsApplied` (sent as negative dB).
- `ARsaWriteStopsTheDeviceBeforeTheFirstSetCallAndSendsOneSetSettings` (calls in request order; the sweep entries share one `SPECTRUM_SetSettings` at the position of the first; a `generator.level` written while off makes no Stop).
- `ARsaSetSettingsStatuses1101_1103_1104RejectOnlyTheirEntries` (3001 and 101 end the write with the mapped `Error`).
- `ARsaWriteReportsSideEffectsAndRaisesTheSettingsSequenceOncePerChangingWrite` (`continuous` does not raise it).
- `ARsaWritesToReadOnlyParametersAreRejected`.
- `ARsaReadsStatusInfoAndGnssValues` (107 reads false).
- `ARsaGeneratorRulesForLevelAndSwitchOn` (no level and NaN rejected; −2.9 and 0.0 applied as the device takes it — the plugin adds no limit of its own, P5z; −43.1 sent and `coerced` to the read-back; enable before level; level kept while off; on, −25, off, on).
- `ARsaFailedGeneratorLevelSwitchesTheOutputOffAgainAndRejects` (the level and the output entries of that write are rejected).
- `ARsaGeneratorStaysOnAcrossAWriteOfASpectrumSetting`.
- `ARsaTraceBecomesAFrameWithProvenanceSequenceAndFlags` (axis, dBm, provenance, `info.*`; `ADC_OVERRANGE`, `REF_OSC_UNLOCK`, `ADC_DATA_LOST`; `LOW_SUPPLY_VOLTAGE` only in `info`).
- `ARsaWaitsInSlicesOfAtMost40MsAndStopsPausesOrCancelsWithinOne` (`pause`: one `SPECTRUM_AcquireTrace` for two `acquire` calls).
- `ARsaReadDuringAnAcquisitionKeepsTheHeldFrameAndAcquireDeliversItFirst` (own sequence, `time_start`, grid and provenance; no other call while pending).
- `ARsaWriteDuringAnAcquisitionStopsItAndDropsTheFrame`.
- `ARsaStoppedAcquiresOnlyWhenArmedPollsStatusEveryTenSecondsAndSingleSweepClearsTheFlag`.
- `ARsaEstimateAndBusyFollowTheRules` (§2f: first estimate, last duration + 20 % measured at ready, report every 250 ms and never 1, busy for a read, extension, none for a short one or for `acquire`).
- `ARsaTriggeredAcquisitionWaitsWithoutBlockingAndAReadEndsIt` (`trigger.mode` normal, never ready: `acquire` returns `{}` without a frame within the trigger wait, the next waits for the same acquisition; a `read` calls `DEVICE_Stop` and no `SPECTRUM_WaitForTraceReady`; the next `acquire` arms a new one).
- `ARsaAcquisitionOfTenMinutesEndsInATimeoutAndKeepsTheAcquisitionPending` (no `DEVICE_Stop`; the next `acquire` waits again and delivers the frame).
- `ARsaTraceOfAnotherPointCountIsADeviceError`.
- `ARsaVendorStatusesMapToErrorCodes` (one row per set of §2g, the rejecting set inside and outside `write`).

### Hardware tests

The basic tier (label `hardware`) needs only the RSA attached; a test whose RSA is not found skips with a message naming
it. The advanced tier (label `hardware_rf`, plan P5h2) needs the setup `rsa_loopback_<dB>db` — the tracking generator
through that attenuation into the unit's own input, at least 20 dB — and skips unless `RFBENCH_RF_SETUP` names it; the
noise-floor bounds are assertions on what the RF input sees, and the two tests that switch the generator on need the
attenuator cabling to be safe (plan P5h2, [bench rules](../development/hardware_bench.md)).

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `ARsaIsDiscovered` | basic | constructs `RsaDriver` with a loader that counts its calls; one entry `rsa:<serial>` with the sysfs serial of the `0699:a500` unit, label starting `Tektronix RSA`, `in_use` false; the count is 0 |
| `ARsaOpens` | basic | `info.model` `RSA507A`, `info.serial` the address serial; `generator.output` and `gnss.antenna_power` printed as the device holds them (the open reads them and changes nothing, §2d); `sweep.center` 9 kHz to 7.5 GHz, `sweep.points` from 801 |
| `ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor` | `hardware_rf`, `rsa_loopback_<dB>db` | 1.0–1.1 GHz, 801 points, RBW 100 kHz, reference level −30 dBm, preamp off: every level finite in [−105, −65] dBm, median ≤ −75 dBm, max − median < 12 dB (measured: min −96.8, median −83.9, max −75.9 dBm) |
| `ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel` | `hardware_rf`, `rsa_loopback_<dB>db` | center 1 GHz, span 10 MHz, 801 points, RBW 100 kHz, reference level −30 dBm; generator on at −20 dBm: the first frame of the new settings sequence has its maximum anywhere in the span at −20 dBm − the setup's attenuation ± 6 dB (−50 dBm at the bench's 30 dB), and the test prints whether the response is a peak (maximum − median) or flat (the open question of §4 and the measurements below); at −30 dBm the peak is 10 dB ± 2 dB lower; output off: the first frame of the new settings sequence has a maximum at least 20 dB below the −20 dBm peak and max − median < 15 dB (the noise peaks of RBW 100 kHz reach −75 dBm, 25 dB below the −50 dBm response); a setup naming less than 20 dB fails the test |
| `ARsaReadsBackTheSettingsAndRecordsTheCoercions` | basic | writes center, span 1 GHz, points 801, 4001 and 64001, RBW 10 Hz, 3 kHz, 1 MHz and 10 MHz, every window, reference level, attenuation 10 dB (auto off), preamp, every detector; each read-back equals its outcome's value (asserted per write: `applied` or `coerced` with the read-back, never a rejection); start/stop equal center ∓ span / 2 within the coercion; a frame's axis equals the read-back; prints the coercions, which of span and edges the library adjusts, and whether `actualFreqStepSize × (points − 1) == actualStopFreq − actualStartFreq` |
| `ARsaCloseDuringAnAcquisitionReturnsWithin200Ms` | basic | span 3 GHz (about 8 s), in a `DeviceRunner` with a `SteadyClock`; after the first `report`, `close()` returns within 200 ms; `wait_until_released(30 s)`; the log shows `DEVICE_Stop` before `DEVICE_Disconnect` and no `TRKGEN_` call (the close switches no output off, §2d); the next open succeeds |
| `ARsaWriteDuringAnAcquisitionAbortsItAndTheNextFrameCarriesTheNewSettings` | basic | span 3 GHz, write `sweep.span` 1 GHz: the write returns within 2 s and prints how long `DEVICE_Stop` took with the acquisition pending; the first frame after it has the new settings sequence and axis |
| `ARsaReadDuringAnAcquisitionWaitsKeepsTheFrameAndTimesTheAcquisition` | basic | a `read` during an acquisition returns after it and the frame is still delivered; span 1 GHz (center as in the noise-floor test); for RBW 10 Hz, 3 kHz, 1 MHz and 10 MHz and points 801, 4001 and 64001 it asserts a frame of that many points and a duration below the 10 min timeout, and prints whether one Get while pending blocks and each duration |
| `ARsaRunsInARunnerForSixtySeconds` (label `hardware_rf;hw_long`) | `hardware_rf`, `rsa_loopback_<dB>db` | 1 GHz, span 10 MHz; frames for 10 s; a write of `rbw` during acquisition; generator on at −20 dBm for 10 s, off; `continuous` false for 25 s: no frame, statuses polled, `single_sweep` gives one frame; no `unresponsive` event, no `Code::disconnected` |
| `ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack` | `hardware_rf`, `rsa_loopback_<dB>db` | open, generator on at −20 dBm, close without switching it off; `wait_until_released`; the guard's log holds no `TRKGEN_SetEnable(false)` and no `GNSS_SetAntennaPower(false)` (the close switches no output off, §2d); open again: `generator.output` equals `TRKGEN_GetEnable` (the bench reads false: §2d) and is printed, `gnss.antenna_power` printed; prints `TRKGEN_GetOutputLevel` with the output on; the device stays open: the fixture's teardown switches the generator off (hardware_bench.md rule 4) and checks the claim ends |
| `ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached` | `hardware_rf`, `rsa_loopback_<dB>db` | 1 GHz, span 10 MHz, RBW 100 kHz, reference level −30 dBm, trigger `normal`, `video`, `rising`, level 5 dB above the generator's input level (−20 dBm − the attenuation); in a runner: with the generator off at most 10 frames in 3 s (noise spikes; the bench gave 1–5), with it on at −20 dBm at least 100 (the bench: about 2560); trigger back to `auto` |
| `ARsaUnitsTracesAndVbwMatchTheDevice` | `hardware_rf`, `rsa_loopback_<dB>db` | 1 GHz, span 10 MHz, RBW 100 kHz, reference level −30 dBm, generator at −20 dBm: the device's own V and dBmV traces of the tone match the plugin's conversion of the dBm trace within 1 dB (bench 2026-12-14: +0.07 dB in V, −0.11 dB in dBmV), `ref_level` reads back 7.071 mV in V, `trace[2]` with the `rms` detector joins the frame next to the peak trace, `vbw` 1 kHz with `vbw.enabled` is `applied`; unit, trace 2 and VBW are set back, also on failure |

### P10a measurements

Measured on the bench unit (RSA507A B010676, firmware V1.1, FPGA V3.30, hardware V7, API 1.0.0014) on 2026-12-10; none changed the code.
- The Gets do not block while an acquisition is pending (`CONFIG_GetCenterFreq` returned in under 0.1 ms in every case); the busy rule of §2f stays as specified. Acquisition durations for span 1 GHz, 801 points: RBW 10 Hz 20.6 s, 3 kHz 4.1 s, 100 kHz 2.0 s, 1 MHz and 10 MHz 3.0 s; 4001 and 64001 points at RBW 100 kHz 2.0 s (no dependence on points). A span of 10 MHz at RBW 100 kHz delivers about 850 frames per second.
- The grid is inclusive (`actualFreqStepSize × (points − 1) == actualStopFreq − actualStartFreq` for 801, 4001 and 64001 points); the library adjusts neither span nor edges (`actualStartFreq`/`actualStopFreq` equal center ∓ span / 2). Only the RBW is rounded: 10 → 10.0000003, 3000 → 2999.98, 1e6 → 998681.5, 1e7 → 9602707.2 Hz (reported `coerced`). A span below the RBW is refused with 1103, so a write that lowers the RBW goes first.
- The noise floor at 1.0–1.1 GHz, RBW 100 kHz, reference level −30 dBm, preamp off: minimum −96.8, median −83.9, maximum −75.9 dBm. The generator at −20 dBm gives a peak at the center point (point 400 of 801) of −50.3 dBm over a median of −86.7 dBm, at −30 dBm −60.0 dBm (9.7 dB lower); with the output off the maximum is −78.0 dBm. `TRKGEN_GetOutputLevel` with the output off returns status 3004.
- `DEVICE_Stop` with an acquisition of span 3 GHz pending took 0.72 s and did not wait for its end; a write of `sweep.span` during that acquisition returned in 0.72 s.
- The tracking generator output is a carrier at the center frequency.
- 2026-12-14: the tracking generator reads off after a close (`DEVICE_Disconnect`) and a new open (§2d). The library writes its calibration cache to `Tektronix/RSA/` in the process's current directory (`USB/CalibrationCache/RSA507A/<serial>/FactoryCal`, `MFCFactoryCal`, `NormalizationCache`) at connect.
