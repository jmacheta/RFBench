# Plugin `rsa`: Tektronix RSA507A

The plugin drives the analyzer through the vendor's RSA API, loaded at run time. Only the RSA507A is supported. Sources of
the vendor facts: the header `RSA_API.h` 1.0.0014, its release notes and the SoapyRSA driver.

## 1. Identity and connection

- USB vendor `0699` (Tektronix). A device is an RSA when the vendor ID is `0699`, the product string starts with `RSA` and the
  USB serial is not empty; the product ID is not matched (RSA507A: `0699:a500`). The serial is the analyzer's serial number.
- **Discovery reads sysfs only** and never loads the vendor library. Entries are `rsa:<serial>`, label
  `Tektronix <product> <serial>`; `in_use` for an open address or a serial this process has claimed. A unit held by another
  process is listed with `in_use` false. `DEVICE_Search` is not known to be safe while a connection exists, so only
  `open_rsa` calls it, and only while the process holds none.
- The address has no options. The server runs the plugin in a process of its own per open analyzer and per discovery
  ([server internals](../server.md#process-host)), so a library that hangs or crashes ends with its host.
- One analyzer per process: the library has one global connection. A second `open` returns `busy` naming the open serial;
  another process that holds the unit gets "Failure to claim Tektronix USB interface".
- Prerequisites from the vendor: `/etc/cyusb.conf`, a udev rule for vendor `0699` (`MODE="0666"`, `power/autosuspend` -1) and a
  USB 3.0 port. The library writes a calibration cache to `Tektronix/RSA/` in the process's working directory at connect.

## 2. Vendor library and API

### 2a. Loading

- Candidates, in order: `libRSA_API.so` (the loader's search), `/usr/local/lib/libRSA_API.so`. No environment variable or
  setting selects the library. It is loaded by the first `open`, never by the module or by discovery.
- Loading needs, in order: `LIBUSB_DEBUG=0`; `libstdc++.so.6` and `libusb-1.0.so.0` with `RTLD_GLOBAL`; `libcyusb_shared.so` from
  the candidate's folder with `RTLD_GLOBAL`; then the library with `RTLD_LOCAL | RTLD_DEEPBIND` (without `DEEPBIND` in sanitizer
  builds). Handles are never closed. If no candidate loads: `unsupported`, "cannot load the Tektronix RSA API (...)".
- **Version rule:** `DEVICE_GetAPIVersion` exactly `2.0.0096` is refused (it delivers every IQ block twice); every other
  version is accepted (1.0.0014 Linux, 3.23.0022 and 5.6.0295 Windows work).

### 2b. The `Api` seam

The plugin calls the library only through `vendor::Api` (`plugins/rsa/src/include/rfbench/plugins/rsa/rsa_api.hpp`), plain
function pointers written from the header with its names, enum values and layout (checked by `static_assert`). The X-macro
`RFBENCH_RSA_FUNCTIONS` defines the struct and `resolve_api`; a new function is added there and to the fake
(`tests/fake_rsa.hpp`). `DEVICE_Reset`, `TRIG_SetTriggerTime`, `TRIG_GetTriggerTime` and `TRIG_ForceTrigger` are deliberately
not members. Unit tests inject the fake and a clock; `rsa_device.hpp` holds `open_rsa` and `RsaDriver`.

### 2c. Limits

The library reports the limits (RSA507A: center 9 kHz to 7.5 GHz, span 1 kHz to 7.5 GHz, RBW 10 Hz to 10 MHz, 801 to 64001
points). Fixed in the plugin: reference level -130 to +30 dBm, attenuator 0 to 51 dB in whole dB, tracking generator level
-43 to -3 dBm. A unit without tracking generator or GNSS (`*_GetHwInstalled`) lacks those parameters.

### 2d. Open and close

- A process-wide claim `{serial, phase}` (connecting, connected, disconnecting) guards the library. An open during
  `disconnecting` waits for it (30 s, `busy_until` meanwhile), then `busy`.
- `open_rsa`: version check, `DEVICE_Search` for the serial, `DEVICE_Connect` (about 4 s, 7 s the first time; cannot be
  interrupted), `DEVICE_GetInfo` (serial must match), installed functions, limits, the read-back list (2e), `POWER_GetStatus`
  (power rows only if it answers 0).
- **Open only reads:** no preset, no `SPECTRUM_SetDefault`, no `DEVICE_Stop`, no reference or GNSS set, no trace setup, no
  output switched off. The unit and reference level are the device's.
- **Close:** the destructor makes no vendor call; it starts a detached thread that runs `IQSTREAM_Stop` / `DPX_SetEnable(false)` /
  `DEVICE_Stop` as needed, then `DEVICE_Disconnect` (4 s the first time, 0.2 s later), then releases the claim.
  `RsaDriver::wait_until_released` holds a plugin host until then. Close switches no output off; the library or the instrument
  turns the tracking generator off across disconnect and connect.

### 2e. Write and read

- Entries are validated in order against the schema and then the rules of section 4; a rejected entry makes no call.
- A write that needs a vendor call first ends a running IQ stream and a pending acquisition with `DEVICE_Stop` (the library
  changes settings only while stopped).
- Calls go in request order, but all center entries share one `CONFIG_SetCenterFreq` and all sweep, RBW, window, VBW, points
  and unit entries share one `SPECTRUM_SetSettings`, sent **after** the center (else a wide span is checked at the old center and
  returns 1104). Zero span ends the write with the IQ configuration.
- A failed call rejects its entries with the vendor text (table in 2g); the other calls are still made. `SetSettings` rejects
  every spectrum entry, except 1101 (only `sweep.points`), 1103 (`sweep.span`, `rbw`), 1104 (the sweep entries).
- Read-back decides `applied` or `coerced`: frequencies within 1e-9 relative, `rbw`/`vbw` within 1e-4 (the library rounds by
  ppm), other reals 1e-6. A write reads the spectrum, trigger, generator and status Gets; `clock.*`, `gnss.*` and `gps.*` also
  read the reference and GNSS family. A Get answering "unavailable" (2g) gives no value.
- A spectrum write is what increments the settings sequence; enabling or disabling a trace or changing the unit also rebuilds
  the schema.

### 2f. Acquire

- One acquisition is `SPECTRUM_AcquireTrace` (zero span: `IQBLK_AcquireIQData`); the library does not wait in it. The plugin
  waits in `SPECTRUM_WaitForTraceReady(40 ms)` slices, checking for stop; then reads each **enabled** trace (a disabled one
  returns status 0 and zeros), `SPECTRUM_GetTraceInfo` and three `DEVICE_GetEventStatus`.
- A frame that a `read` or `single_sweep` finished is held and delivered next, unless a write dropped it. The grid is inclusive
  and comes from the read-back at arm time.
- Estimate for the first sweep after a settings change `1 s + 3 s * span / 1 GHz`, later the last duration plus 20 %. After
  10 min without a trace: `timeout`, the acquisition stays pending.
- With `trigger.mode` `normal` a wait past the estimate is a trigger wait: the device stays responsive, the status reports
  `waiting for trigger`, `acquire` returns and is re-entered, and no timeout applies. `read` then ends it with `DEVICE_Stop`.
- While an acquisition is pending the plugin makes no other call than the wait, reads and `DEVICE_Stop` (plus the status
  poll of a trigger wait). With `continuous` false and nothing armed the status, GNSS and power values are polled every 10 s.
- `align` (about 2 s, blocks, `busy_until`) ends a running acquisition and re-reads the status values.
- `preset` ends a running acquisition and calls `CONFIG_Preset` and `SPECTRUM_SetDefault`; the DPX, trace and display settings the library leaves come from `default_value`. Not verified on hardware.
- Frame flags from `acqDataStatus`: `ADC_OVERRANGE` 0x1 is `overload`, `REF_OSC_UNLOCK` 0x2 `uncalibrated`,
  `ADC_DATA_LOST` 0x20 `gap`, `LOW_SUPPLY_VOLTAGE` 0x10 only `info.acq_status` and a log line.

### 2g. Errors

Messages are `RSA <function> failed: <text> (<code>)`.

| Vendor status | Result |
| --- | --- |
| 101, 3101-3104, 3106 (disconnected) | `disconnected` |
| 102, 3105 | `unsupported` |
| 3001 | `timeout` |
| 3002 | `io_error` |
| 302, 1101, 1103, 1104 | inside `write`: entries rejected; else `invalid_argument` |
| 106, 107 (GNSS), 3010 (external reference not enabled) | from the GNSS and reference-frequency Gets: "not on", no error |
| others (3009 LO lock, 3502 no aux data, ...) | `device_error`; inside `write`: rejected |

### 2h. Never call

`TRKGEN_SetEnable(true)` or `TRKGEN_SetOutputLevel` outside the generator rules (section 4; an RF output), any `Set` from open
or close, `DEVICE_Search` while connected. The plugin adds no safety limit of its own: it sends what the user writes. Bench
rules for tests are in [hardware_bench.md](../development/hardware_bench.md).

### 2i. Overload

- The flag is per acquisition, not sticky; `DEVICE_GetEventStatus(DEVEVENT_OVERRANGE)` also reads once and clears.
- With a -51 dBm tone it needs the preamp on and attenuator 0 dB, and a reference level at or below about -60 dBm (the flag is
  intermittent at the threshold; below it the trace compresses). With the preamp off or automatic attenuation it was not
  produced at any reference level. The IQ block and IQ stream have their own overrange bits.
- `max_input_level` follows the data sheet's "maximum safe input": +33 dBm with 20 dB or more attenuation and a center of
  10 MHz or more, +20 dBm below 20 dB, +13 dBm below 10 MHz. The preamp does not change it.

## 3. Quirks

- `Spectrum_Settings.actualVBW` reads 0 although VBW works; read `vbw`.
- The reference level is in dBm whatever the vertical unit; trace values follow the unit (dBmV = dBm + 46.99).
- Notes 1.0.0014 claim no GNSS, audio, power or reference time, yet `GNSS_*` works. Repeated connect and disconnect over more
  than 2 hours segfaults: one connect per `open`.
- The library can hang ignoring SIGTERM; later starts fail to claim the interface until that process gets SIGKILL.
- Sweeps: spans up to 40 MHz run at 140-850 frames/s; 1 GHz and more take 2 s or more (whole seconds, set by the library, not
  by RBW settings, preamp, trigger, trace count or points). RBW 10 Hz over 1 GHz takes 20 s. `DEVICE_Stop` with a 3 GHz sweep
  pending takes 0.7 s. The Gets do not block while an acquisition is pending.
- RBW is rounded (3 kHz reads 2999.98, 10 MHz 9602707); a span below the RBW is refused (1103), so lower the RBW first. The
  library adjusts neither span nor edges.
- `TRKGEN_GetOutputLevel` with the output off returns 3004, as does `TRKGEN_SetOutputLevel`.
- Reference source: reads internal at open. `FRS_EXTREF` without a signal returns 3009 and stays internal; `FRS_GNSS` is
  accepted with the receiver off; `FRS_USER` with nothing stored returns 0 and reads internal; `CONFIG_GetExternalRefFrequency`
  returns 3010 on internal; setting the correction mode returns 302 with internal source and receiver off.
- GNSS: `GNSS_GetSatSystem` and `GNSS_GetNavMessageData` return 107 while the receiver is off. The GGA format of the message
  buffer is unverified (no sky signal at the bench). `POWER_GetStatus` returns 3502 on the RSA507A: no power rows.
- The preamp lowers the noise floor by about 20 dB; the reference level barely moves it.

## 4. Schema

"Coerced" means a value outside a range is clamped or rounded and reported; a wrong type is rejected.

| Id | Type, range | Notes |
| --- | --- | --- |
| `mode` | `analyzer`, `iq`, `dpx` | plugin state; changes the schema |
| `sweep.center`, `.start`, `.stop`, `.span` | Hz, library ranges; span 0 is zero span | entries apply in order: start keeps stop, stop keeps start, center keeps span |
| `sweep.points` | 801-64001, odd only | even counts round up |
| `sweep_time` | 0.001-2.2 s, default 0.1 | zero span only |
| `rbw`, `vbw`, `vbw.enabled` | Hz (log) | no automatic RBW or VBW |
| `window` | `kaiser`, `mil_6db`, `blackman_harris`, `rectangle`, `flat_top`, `hann` | |
| `unit.power` | `dBm`, `W`, `V`, `A`, `dBmV` | the open keeps the device's |
| `ref_level` | -130 to +30 dBm expressed in the unit (50 ohm) | W, V, A must be positive |
| `display.range` | 10-200 dB, default 100 | plugin only |
| `attenuation.auto`, `attenuation` | 0-51 dB | writing the value switches auto off; the vendor value is negative |
| `max_input_level`, `preamp` | dBm (read-only), boolean | 2i |
| `detector`, `trace[2\|3].enabled`, `.detector` | `peak`, `neg_peak`, `rms`, `sample` | `rms` is the vendor's voltage RMS average |
| `trigger.mode` | `auto`, `normal` | no `single` |
| `trigger.source`, `.slope`, `.level`, `.position` | `external`, `video` (IF power); `rising`, `falling`, `either`; dBm; 0-100 % | |
| `generator.output`, `.level`, `.frequency` | level below -43 dBm coerced; frequency = center, read-only | present with the generator |
| `continuous`, action `single_sweep`, action `align`, action `preset` | | |
| `info.*` | model, serial, firmware, FPGA, hardware, API version | read-only |
| `status.over_temperature`, `.warmed_up`, `.alignment_needed` | | polled |
| `status.adc_overrange`, `.ref_osc_unlock`, `.low_supply`, `.data_lost`, `status.event_overrange`, `.event_trigger`, `.event_1pps` | | from the last frame |
| `clock.source` | `internal`, `external` (10 MHz), `gnss`, `user` | `user` needs the action `store_reference` first; the library forgets it at close |
| `clock.reference_rate`, `status.reference_time_source` | read-only | the rate has no value unless external |
| `gps.receiver`, `gnss.system`, `gnss.antenna_power`, `gnss.freq_correction`, `gnss.time_align` | | with the GNSS hardware; the system has no value while off |
| `status.gnss_freq_correction`, `.gnss_freq_quality`, `.gnss_time_aligned` | read-only | unverified |
| `position.latitude`, `.longitude`, `.altitude`, `.fix`, `.satellites` | read-only, from GGA sentences | no values without a fix |
| `status.external_power`, `.battery_*` | read-only | only if `POWER_GetStatus` works |

Streams: `spectrum` (traces `trace[1..3]`, in the selected unit over Hz, or over s in zero span), `rx` (mode `iq`), and in
mode `dpx` `spectrum`, `persistence` and `spectrogram`. Not offered: audio, IF stream, reference time, ENBW per window,
the time trigger (in the header, not in the API manual).

**Rules.**

- A sweep value out of range is coerced; a resulting center or span out of range rejects all sweep entries of the write. A start
  above the stop moves the other edge to keep `minSpan` (1 kHz). A window starting below 0 Hz is refused by the library (1104).
- **Generator:** `generator.output` on needs a known level. The order is fixed by the library: enable, then level (the level is
  refused before), so for a few milliseconds the output runs at the device's default (about 0 dBm). A failed level call turns
  the output off. The level is sent as written (no plugin limit) and kept while the output is off. The generator survives
  `DEVICE_Stop`/`Run`.
- **Trigger:** gates the swept spectrum. `video` compares the IF power of the whole acquisition band, so it reads above a
  tone's level (noise alone can fire it at -50 dBm with reference level -30). `DEVEVENT_TRIGGER` reads true in free run too.
  Slope direction is unverified (a steady signal cannot show it).
- **Position:** `GNSS_GetNavMessageData` returns only new bytes; the plugin buffers lines, parses `$..GGA` with checksum, and
  the last GGA of a read wins. Fix quality 0 is `none`, 1-8 the NMEA qualities. A receiver that is off clears the position.
- **Zero span** (`sweep.span` 0): level at the center against time from one IQ block. The bandwidth is `rbw` clamped to
  100 Hz-40 MHz (an IQ filter); the rate is 56 MS/s / 2^N, the smallest at or above 1.4 x bandwidth; the block is at most
  2.25 s. Samples are volts at 50 ohm: power W = (I^2 + Q^2) / 100. Points are groups of samples reduced by each trace's
  detector. **The library aborts the process on an IQ acquisition with the spectrum measurement enabled**, so the plugin
  disables it first.
- **IQ mode:** stream `rx`, channel `rx[1]`, CF32 volts. `iq.sample_rate` 56 MS/s / 2^N (N 0-12), bandwidth 5/7 of it;
  `iq.bandwidth` 9.8 kHz-40 MHz, the library picks the lowest rate holding it. Every rate is sustained without loss. The first
  block after `IQSTREAM_Start` sometimes carries a transfer discontinuity; the upper 16 bits of `acqStatus` are the run's sticky
  copy and are ignored. A consumer that stalls up to 3 s loses nothing. `x` is seconds from the first block of the settings
  sequence (timestamp ticks at 112 MHz). A pause leaves the stream running (the next block has `gap`).
- **DPX mode** (run only against the fake and a vendor-library probe; unverified through the plugin): span up to 40 MHz, RBW
  from `DPX_GetRBWRange` (minimum 999.881 Hz; maximum 312 kHz at 100 kHz span, 5 MHz from 10 MHz), points 201-5001 columns,
  `dpx.points_per_pixel` 1/3/5, `dpx.level_top`/`bottom` -200 to 50 dBm, `dpx.persistence` 0.05-60 s or infinite,
  `dpx.spectrogram*` (line time, detector), trace modes `average`, `max`, `max_hold`, `min`, `min_hold` (only max hold, min,
  average checked). Bitmap: `float`, width x 201 rows, row 0 at the top, values are decaying hit counts. Traces are in watts,
  whatever the y unit. Frames every 16-20 ms; a new frame only after `DPX_FinishFrameBuffer`. The bitmap and spectrogram are sent
  at most every 100 ms. The spectrogram's lines come about 50 times faster than the line time set (unexplained).

## 5. Tests

- Unit tests (`rfbench_ut_rsa`) run on the fake `Api`; `tests/data/` holds recordings captured on the loopback (IQ in volts, DPX
  traces in W, each with a JSON of its settings and levels) that the `RsaRecordings` tests check.
- Hardware tests (`rfbench_hw_rsa`, labels `hardware` for the basic tier, `hardware_rf` for the advanced one; need
  `RFBENCH_HARDWARE=1`, opening takes 10-15 s) wrap the library in a guard that logs the generator, antenna power, stop and
  disconnect calls and refuses a generator level above -20 dBm and antenna power on. The advanced tier needs
  `RFBENCH_RF_SETUP=rsa_loopback_<dB>db`: the tracking generator through at least 20 dB into the unit's own input. The fixture's
  teardown switches the generator off and waits for the claim to end. See [bench rules](../development/hardware_bench.md).
