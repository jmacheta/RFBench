# Plugin `soapy`: SDRs over SoapySDR (LimeSDR first), receive only

Step P5i implements a receive-only SDR plugin over the SoapySDR C++ API, so the LimeSDR and later other SDRs share one
plugin. The bench unit is a **LimeSDR-USB** (USB 3.0, `1d50:6108`, LimeSuite 23.11, SoapySDR 0.8.1). Facts come from the
installed headers (`/usr/include/SoapySDR`, 0.8.1) and the SoapySDR/LimeSuite API model; a fact that only a measurement can
settle is listed in §5 "P5i measurements". **Receive only:** nothing in this plugin transmits (§2 safety).

## 1. Identity and connection

- SoapySDR, the C++ `SoapySDR::Device` interface (0.8.1). The plugin links the import target `SoapySDR` and is built only
  when `find_package(SoapySDR CONFIG QUIET)` finds it (`plugins/CMakeLists.txt`); CI, which has no SoapySDR, builds the rest
  without it.
- Address: `soapy:driver=<driver>[,serial=<serial>]`, e.g. `soapy:driver=lime` or `soapy:driver=lime,serial=0009070602503135`.
  `driver` selects the SoapySDR driver to open; `serial` picks one unit when a driver has several. The plugin defines no
  other address option; `open` returns `Error{Code::invalid_argument}` naming the first option of an address that has any.
- **Discovery enumerates only the drivers in the plugin's list** (default `lime`), one `SoapySDR::Device::enumerate("driver=<name>")`
  per driver — never an unfiltered `enumerate()` — so no other module opens a device (the PlutoSDR, LibreCAL and ST-Link stay
  untouched) and no serial port is opened. **Only drivers in the list are opened**: an address whose `driver` is not in the
  list is `invalid_argument` before any `SoapySDR::Device::make`, so no other module's device is ever reached through an
  address either. The list is the plugin's own (default `lime`); an address cannot widen it.
  Each enumerated device becomes `Found{address "soapy:driver=<driver>,serial=<serial>", label "<name> <serial>", serial, in_use}`;
  `in_use` is true when the address is in `DiscoveryContext::open`. A device without a serial is listed by its driver address
  (no `serial=` part); two serial-less devices of one driver then collapse into one entry.
- The bench unit (read on 2026-12-11): `driver=lime, label=LimeSDR-USB [USB 3.0] 9070602503135, media=USB 3.0, module=FX3,
  name=LimeSDR-USB, serial=0009070602503135`. Native stream formats include `CS16` and `CF32`.
- One unit per address. The plugin holds one `SoapySDR::Device` per open device; SoapySDR's `Device::make`/`unmake` pair is
  matched in the device's destructor.

## 2. The SoapySDR seam and safety

### Safety (receive only)

Nothing transmits: the plugin never sets up a TX stream, never writes, and never sets a TX setting (§2b). The LimeSDR is
attached receive only on this bench ([bench rules](../development/hardware_bench.md)), with an FM antenna on `LNAW`. Every hardware test has a time limit and closes its stream on every path, also on failure; the device
destructor deactivates and closes it. No output exists to switch off, so no test switches one.

### 2a. The `Soapy` interface

The plugin calls SoapySDR only through the abstract interface `Soapy` (`plugins/soapy/soapy_api.hpp`), one real
implementation (`SoapySdr`, over `SoapySDR::Device`) and one fake for the unit tests (`tests/fake_soapy.hpp`). Every method
carries the SoapySDR direction (`SOAPY_SDR_RX`/`SOAPY_SDR_TX`) and channel as the library does. The calls that can fail
(the setters, `setup_stream`, `activate_stream`, `deactivate_stream`) return `device::Result<T>`, and the real
implementation maps a SoapySDR failure — a thrown driver exception, or `readStream` returning a negative code — to a
`device::Error`, so none escapes the plugin; the getters return the library's value. The interface exists so the unit tests
run on the fake with no SoapySDR and no hardware.

The methods the plugin uses (all with `direction = SOAPY_SDR_RX`):

- identity: `driver_key()`, `hardware_key()`, `hardware_info()` (a `Kwargs`; the serial and name);
- channels: `num_channels(direction)`;
- ranges: `frequency_range(direction, ch)`, `sample_rate_range(direction, ch)`, `bandwidth_range(direction, ch)`,
  `gain_range(direction, ch)` (overall), `gain_range(direction, ch, element)`;
- lists: `list_gains(direction, ch)`, `list_antennas(direction, ch)`;
- get/set: `get_frequency`/`set_frequency`, `get_sample_rate`/`set_sample_rate`, `get_bandwidth`/`set_bandwidth`,
  `get_gain`/`set_gain` (overall and per element), `get_antenna`/`set_antenna`; the setters return `device::Result<void>`
  so a SoapySDR exception never escapes (§2a);
- stream: `setup_stream(direction, format, channels, kwargs)`, `activate_stream`, `deactivate_stream`, `read_stream` (its
  `StreamRead` carries the SoapySDR result, `flags` and `time_ns`), `stream_time_ns`, `close_stream`.

`SoapySdr` wraps one `SoapySDR::Device*` (from `Device::make(Kwargs{"driver":..., "serial":...})`). It never calls
`Device::make` for TX, never `writeStream`, and never passes `SOAPY_SDR_TX` to any method.

### 2b. Safety: receive only, and calibration

**Receive only.** The plugin never calls `setupStream` with `SOAPY_SDR_TX`, never `writeStream`, and never sets frequency,
gain, antenna or bandwidth in the TX direction. A unit test (`ASoapyMakesNoTransmitCall`) asserts the fake saw no call with
`SOAPY_SDR_TX` and that every stream it set up carried `skipCal=true`. The schema has no transmit parameter and no transmit
action.

**Calibration.** SoapyLMS7 (LimeSuite 23.11, `SoapyLMS7/Settings.cpp` and `Streaming.cpp`) queues a calibration of the
channel with component `RF` in four calls: `setupStream`, `setBandwidth`, `setAntenna` and `setFrequency`. It runs the queue
in `activateStream` (`Calibrate(dir == SOAPY_SDR_TX, ch, bw, 0)`, Streaming.cpp:244) unless the stream was set up with the
argument `skipCal=true`. The LMS7002M RX calibration uses the chip's internal TX-to-RX loopback, so the plugin sets up every
stream it creates with `skipCal=true` and no calibration runs; the calls still queue, `skipCal` only stops them running. The
cost is no automatic DC offset and IQ imbalance correction: a DC spike at the center of the trace is expected. `setSampleRate`
and `setGain` queue no calibration.

### 2c. Open and close

`open_soapy(std::unique_ptr<Soapy> sdr, device::Host &host, device::Progress &progress, device::Clock const &clock)` builds
the device (the driver and serial are already in the `Soapy`: `make_soapy_sdr` passes them to `SoapySDR::Device::make`, and
`open` matches the address serial there):

1. Read identity (`driver_key`, `hardware_key`, `hardware_info`); the serial and name from `hardware_info`.
2. `num_channels(SOAPY_SDR_RX)`; the plugin receives on channel 0 (`channel` parameter, §4).
3. Read the ranges and lists the schema needs: `frequency_range`, `sample_rate_range`, `bandwidth_range`, `gain_range`
   (overall), `list_gains`, `list_antennas`, and `gain_range` per element.
4. Bring the device into a known state **before** the stream is activated: write the sample rate 2 MHz clamped into the
   device's range (the open always starts at the plugin's own rate, never at whatever the device happens to run at), and read
   the current frequency and bandwidth, keeping the ones inside their ranges (a frequency outside is replaced by 100 MHz, a
   bandwidth by the sample rate, each clamped into its range). SoapyLMS7 needs the sample rate configured before
   `activateStream`.
5. Set the stream: `setup_stream(SOAPY_SDR_RX, "CF32", {channel}, {skipCal: "true"})`, `activate_stream` (§2b). The read
   block is the FFT size (§3); buffers are allocated here and reused across frames.
6. Read every setting back (§4); the settings sequence starts at 1; `Schema::device_label` is `<name> <serial>`.

`open` reports `busy_until` around the whole initialize and checks `progress.stop_requested()` at the start and after the
stream setup, so a hung open is cancellable. A failure at any step closes what was opened and returns the mapped `Error`.

**Close.** The destructor deactivates and closes the stream (`deactivate_stream`, `close_stream`) and `unmake`s the device.
It makes no blocking wait, so `close` during a `readStream` returns within 200 ms (§3: the read is in slices with a short
timeout and checks `stop_requested()`; the destructor's `close_stream` ends it).

## 3. Acquire: the `iq` and `trace` streams

The device measures one RX stream; the plugin delivers it as two streams from the same read.

- **`iq`** (kind `iq`): one frame per read block, channel `rx[1]`, `std::vector<std::complex<float>>` of the block's samples
  (full scale 1.0). `x` is a `Grid` in `s` measured from the start of the stream run: block *k* covers
  `[k·N/f, (k+1)·N/f]` where `N` is the block size and `f` the sample rate; on a settings-sequence change the stream restarts
  and `x` starts again at 0 (device model §6.3).
- **`trace`** (kind `trace`): the FFT magnitude of one block, channel `trace[1]`, unit `dBFS`, `x` a `Grid` in `Hz` around the
  center: `Grid{center − f/2, center + f/2 − f/N, N}` (the N bin centres, monotonic, DC at index N/2). The block is windowed
  (`trace.window`), a radix-2 FFT of size `trace.fft_size` (a power of two) is taken, and the magnitude is
  `20·log10(|X[k]| / Σw)` where `Σw` is the window's coherent gain, so a unit-amplitude tone reads 0 dBFS; magnitudes are
  floored at −300 dB. The FFT output is fft-shifted so index *i* is frequency `center − f/2 + i·f/N`.

`acquire(sink)` repeats: read one block of `N` complex samples with `read_stream` (timeout 50 ms, so a stop is seen within
~50 ms); deliver the `iq` frame; when the stream time has moved on by at least 1/30 s since the last trace frame, window, FFT
and deliver the `trace` frame. **The trace stream runs at most 30 frames per second of stream time** (`trace_min_interval_s`):
a fast `iq` rate would otherwise deliver thousands of FFTs per second that no consumer reads; the `iq` frames stay complete.
`read_stream` into a buffer the plugin reuses across frames; the frame carries its own copy (the runner keeps frames as
`shared_ptr`). The window's coefficients and their coherent gain are computed when the FFT size or the window changes, never
per block, and the provenance is built once per settings sequence.

**Gaps.** Two signs, both setting `gap` on the **next** frame and moving the `iq` stream's `x` by the time actually lost:

- `read_stream` returning `SOAPY_SDR_OVERFLOW` (−4), a driver that reports it (`readStreamStatus` does; SoapyLMS7's
  `readStream` never does).
- a jump of the `time_ns` the `readStream` returns: the block starts later than the previous one ended by more than half a
  sample. SoapyLMS7's RX FIFO drops its oldest packets silently when the reader is slow (`fifo.h push_packet`), and the
  timestamp is the only sign of it (Settings.cpp `getSampleRate` returns the chip's real rate, so the loss is invisible in
  the rate alone).

Other negative codes: `SOAPY_SDR_TIMEOUT` (−1) is not an error (retry); `SOAPY_SDR_STREAM_ERROR`, `CORRUPTION`,
`NOT_SUPPORTED` map to `device::Error` (`io_error`/`device_error`/`unsupported`).

**Stale samples after a write.** A frequency, gain or antenna write takes the stream time right after it
(`stream_time_ns`); the blocks the driver still holds are older and carry the settings before the write, so they are read
and dropped, not delivered. A sample-rate write needs none of this: SoapyLMS7 deactivates and re-activates its own streams
in `setSampleRate` (Settings.cpp:436-460).

**Stop.** `close` returns `Error{Code::cancelled}` at once. `pause` returns `{}` without aborting the stream (device model
§4.5); the next `acquire` resumes it. `idle` (nobody watches any more) deactivates the stream and returns `{}` — the plugin
stops what it started for acquisition (§4.5) — and the next `acquire` re-activates it. A write that rebuilds the stream while
it is idle sets it up again but does not activate it: idle stays idle. The stream is only closed at close.

**Settings sequence.** A write that changes any `shapes_data` parameter (`rf.frequency`, `rf.sample_rate`, `rf.bandwidth`,
`gain`, `gain.<element>`, `antenna`, `channel`, `trace.fft_size`, `trace.window`) increments it once per write; the `iq` stream
restarts (`x` at 0) and the trace buffers are re-sized when `trace.fft_size` changes.

### 3a. Commands per frame and per write

| | Per frame (`acquire`) | Per write |
| --- | --- | --- |
| Calls | one `readStream` (50 ms timeout, retried on `SOAPY_SDR_TIMEOUT`); the window, FFT and the frames are computed in the plugin, no device call, and the trace frame only every 1/30 s of stream time; on `StopReason::idle` one `deactivateStream` | one Set per entry that needs a device call (`setFrequency`, `setSampleRate`, `setBandwidth`, `setGain`, `setGain` per element, `setAntenna`), then the read-back Gets of the entries the write may have moved (`getFrequency`, `getSampleRate`, `getBandwidth`, `getGain`, `getGain` per element, `getAntenna`); one `readStreamStatus` when a frequency, gain or antenna write applied, to date the stale samples (§3); `channel` and `trace.fft_size`/`trace.window` are plugin-side; a stream rebuild (`deactivateStream`, `setupStream`, `activateStream`) only when the channel changed and applied |
| Audit | Every call is needed: one read per block is the stream's own pace, and the FFT is host-side. Unchanged from the first audit; no query answers a value the plugin already knows. | The read-back Gets confirm what the device applied (device model §4.2); the stream is not rebuilt on a sample-rate write because SoapyLMS7 restarts its own streams in `setSampleRate`. |

## 4. Schema

Ranges "from the device" are read at open (`getSampleRateRange`, `getBandwidthRange`, `getFrequencyRange`, `getGainRange`,
`listGains`, `listAntennas`) and are the plugin's `ranges`; a write outside a range is rejected without a SoapySDR call, as is
a value of a wrong type. The plugin receives on the RX direction only.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `rf.frequency` | real, Hz | `getFrequencyRange(RX)` | rw | yes | | `getFrequency` / `setFrequency` | P5i |
| `rf.sample_rate` | real, Hz | `getSampleRateRange(RX)` | rw | yes | | `getSampleRate` / `setSampleRate` | P5i |
| `rf.bandwidth` | real, Hz | `getBandwidthRange(RX)` | rw | yes | | `getBandwidth` / `setBandwidth` | P5i |
| `gain` | real, dB | `getGainRange(RX)` (overall) | rw | yes | | `getGain` / `setGain` (overall) | P5i |
| `gain.<element>` | real, dB | `getGainRange(RX, element)`, one per `listGains(RX)` | rw | yes | | `getGain(element)` / `setGain(element)` | P5i |
| `antenna` | choice | `listAntennas(RX)` | rw | yes | | `getAntenna` / `setAntenna` | P5i |
| `channel` | integer | 0 to `numChannels(RX)−1`, default 0 | rw | yes | | the channel in use / re-setup on it | P5i |
| `trace.fft_size` | integer, `spectrum.points` | powers of two 256–16384, default 4096 | rw | yes | `spectrum.points` | plugin copy / plugin copy (re-size buffers) | P5i |
| `trace.window` | choice | `rectangle`, `hann`, `blackman_harris`, default `rectangle` | rw | yes | | plugin copy / plugin copy | P5i |
| `info.driver`, `info.hardware`, `info.serial`, `info.name` | text | | r | no | | `getDriverKey`, `getHardwareKey`, `hardware_info` at open | P5i |
| stream `iq` | iq; channel `rx[1]`, complex vs s | | | | | `read_stream` | P5i |
| stream `trace` | trace; channel `trace[1]`, dBFS vs Hz | | | | | FFT of `read_stream` | P5i |

Rules of the rows:

- **No semantic tag for the SDR settings yet.** The IQ/spectrum tags of layer 2 come with P8 (device model §5, §12); P5i leaves
  `rf.*`, `gain*`, `antenna`, `channel` untagged. `trace.fft_size` carries `spectrum.points` (the trace's point count). No new
  tag is added to device_model.md for P5i.
- **Per-element gain.** `gain.<element>` ids are the `listGains(RX)` element names lower-cased with characters outside
  `[a-z0-9_]` replaced by `_`; the plugin keeps the map back to the device's element name for the SoapySDR call. Two names
  that sanitize alike (`LNA W` and `LNA_W` both → `lna_w`) get `_2`, `_3` suffixes, so the schema never holds a duplicate id.
- **`channel`.** An integer RX channel index. A write to another channel deactivates and closes the current stream and sets one
  up on the new channel (§2c step 4); the stream's channel set stays `rx[1]`, so no schema change. The new channel's ranges,
  gain elements and antennas are re-read and the schema rebuilt, so a multi-channel device with per-channel differences is
  correct on the new channel.
- **Read-only.** A write to an `info.*` id is `rejected` "read-only"; the schema marks them `access: read`.
- **`rf.sample_rate` does not rebuild the stream.** SoapyLMS7 deactivates and re-activates its own streams inside
  `setSampleRate` (Settings.cpp:436-460), so the plugin only writes the rate and reads it back; the `iq` run restarts with
  the settings sequence (`x` at 0). A driver that cannot re-tune a running stream would need the rebuild; the plugin's list
  holds SoapyLMS7 only.
- **`info.serial` is empty on the LimeSDR-USB**, which does not report its serial through `getHardwareInfo`; the discovery
  finds the serial by enumeration (§1), so the address and the `Found` carry it even though `info.serial` does not.
- **Settings sequence.** One increment per `write` that changed any `shapes_data` value, as read back.

## 5. Tests

- Unit tests (`rfbench_ut_soapy`, suite `Soapy`) run on the fake of the `Soapy` interface (`tests/fake_soapy.hpp`) through
  `open_soapy` with the fake injected: ranges, settings and stream samples are scripted and every call (with its direction) is
  logged. No SoapySDR and no hardware, except `TheSoapyModuleLoads`, which loads the built module and lets its discovery
  enumerate the `lime` driver (it only checks that enumeration does not fail).
- Hardware tests (`rfbench_hw_soapy`, suite `SoapyHardware`, label `hardware`, `TIMEOUT` per test; skipped unless
  `RFBENCH_HARDWARE=1`; a test whose LimeSDR is not found skips with a message naming it). They open the real `SoapySdr` and
  run receive-only; every test deactivates and closes the stream on every path, also on failure, and has a time limit.
- The bench ([bench rules](../development/hardware_bench.md)): the LimeSDR is attached, receive only, with an FM antenna on `LNAW`. No signal is needed for these tests. Nothing transmits.

### Unit tests

- `TheSoapyModuleLoads`.
- `ASoapyBuildsTheSchemaFromTheFakeRanges` (the `rf.sample_rate`, `rf.bandwidth`, `rf.frequency`, `gain` ranges and the
  `gain.<element>`, `antenna` lists come from the fake's `getSampleRateRange`/`getBandwidthRange`/`getFrequencyRange`/
  `getGainRange`/`listGains`/`listAntennas`).
- `ASoapyReadsBackEverySetting` (write each of `rf.frequency`, `rf.sample_rate`, `rf.bandwidth`, `gain`, `gain.<element>`,
  `antenna`, `channel`, `trace.fft_size`, `trace.window`; each reads back `applied` or `coerced`, never `rejected`).
- `ASoapyIqBlocksHaveTheSizeAndTimestamps` (the `iq` frame's block size and its `x` grid in seconds from the stream start; the
  grid restarts at 0 on a settings-sequence change).
- `ASoapyOverflowSetsGapOnTheNextFrame` (a `read_stream` returning `SOAPY_SDR_OVERFLOW` marks the next frame `gap`).
- `ASoapyTimestampJumpSetsGapAndMovesTheTime` (the fake's timestamp jumps with no error code: `gap` is set and the frame's
  time moves by the real jump).
- `ASoapyDeliversAtMostThirtyTraceFramesPerSecondOfStream` (1 s of fake stream gives 30 ± 1 trace frames while the `iq`
  frames stay complete).
- `ASoapyDropsTheStaleSamplesAfterAWrite` (the blocks older than the stream time taken after a frequency write are read and
  dropped, not delivered).
- `ASoapyFftOfAKnownToneFindsTheBinAndLevel` (a complex tone at a known bin, rectangular window: the peak is at that bin and
  the level is within 0.1 dB of 0 dBFS).
- `ASoapyMakesNoTransmitCall` (the fake saw no call with `SOAPY_SDR_TX` over open, a write of every setting and an acquire,
  and every stream was set up with `skipCal=true`).
- `ASoapyCloseDuringAReadStreamReturnsWithin200Ms` (a `read_stream` that blocks; `close` ends it within 200 ms).
- `ASoapyRejectsWritesOutsideTheRanges` (a sample rate inside the fake's range gap and a value below a range are `rejected`,
  the fake's state is unchanged).
- `ASoapyRejectsWritesToReadOnlyParameters` (a write to an `info.*` id is `rejected` "read-only").
- `ASoapyDriverRejectsABadAddress` (a non-`soapy` plugin, an unknown locator key or option, a missing driver, and a `driver`
  that is not in the plugin's list are `invalid_argument`; no device is made).
- `ASoapyIdleStopsTheHardwareStream` (`idle` deactivates the stream without closing it, and the next `acquire` re-activates
  the same handle).
- `ASoapyWriteWhileIdleKeepsTheStreamIdle` (a channel write after `idle` sets the stream up again but does not activate it;
  the next `acquire` does).
- `ASoapyRateWriteDoesNotRebuildTheStream` (a sample-rate write leaves the stream set up once: SoapyLMS7 restarts its own
  streams in `setSampleRate`).
- `ASoapyChannelWriteRebuildsTheSchemaOfTheNewChannel` (the fake's second channel reports another gain element and antenna
  list: the write rebuilds the stream, the schema follows the new channel, and `schema_changed` is set).

### Hardware tests

Level 1 needs only the LimeSDR attached; a test whose LimeSDR is not found skips with a message naming it. The rate tests
(`...StreamsTenSecondsOfIq...` and `...FindsTheHighestSustainableSampleRate`) are **measured in a Release build**: a Debug
build's unoptimized FFT is host-bound, so there the no-gap and continuity assertions still hold but the measured throughput
says nothing about the device.

| Test | What it does and expects |
| --- | --- |
| `ALimeSdrIsDiscovered` | `soapy:driver=lime` (or the serial form) is listed with the unit's serial and a label naming the LimeSDR |
| `ALimeSdrOpens` | opens, `info.hardware` names the unit (`info.serial` is empty on this device, §4), prints the serial and the ranges |
| `ALimeSdrReadsBackEverySetting` | writes each setting to a valid value and reads it back `applied` or `coerced`, never `rejected`; prints the coercions |
| `ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap` | 10 MS/s, 10 s of `iq`: blocks arrive with no `gap` and consecutive `x`; prints the block count and the mean rate |
| `ALimeSdrFindsTheHighestSustainableSampleRate` | steps 10, 15, 20, 25, 30, 40, 50, 61.44 MS/s, 10 s each, and stops at the first rate that is not sustained; asserts the rate write was `applied` and prints the rate the chip reads back; a step is sustained when it has no `gap` and the measured rate is ≥ 0.98 × the read-back one, measured after the first 100 ms; prints every step and the highest sustained rate in MS/s and MB/s of CF32 |
| `ALimeSdrTraceFrameAtOneHundredMHz` | a `trace` frame at 100 MHz center: `N` bins, dBFS, finite, axis around the center |
| `ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms` | in a `DeviceRunner` with a `SteadyClock`, `close()` during acquisition returns within 200 ms; the stream is closed on every path |

### P5i measurements

Measured on the bench unit (LimeSDR-USB 9070602503135, LimeSuite 23.11, SoapySDR 0.8.1) on 2026-12-11 in a Release build.
The earlier numbers of this section (a cap at ~19.9 MS/s) came from a build whose per-block work bottlenecked the reader;
with the window table, the in-place shift and the trace bound (§3) the host keeps up with the device up to 50 MS/s.

- **Sustainable sample rate (CF32), the steps of §5, 10 s each, first 100 ms skipped:** asked 10 → device reads 10.00,
  measured 10.00 MS/s (80 MB/s), 0 gaps, sustained; 15 → 15.00/15.00 (120), 0 gaps; 20 → 20.00/20.00 (160), 0 gaps;
  25 → 25.00/25.00 (200), 0 gaps; 30 → 30.00/30.00 (240), 0 gaps; 40 → 40.00/39.99 (320), 0 gaps; 50 → 50.00/49.99 (399.9),
  0 gaps; 61.44 → 61.44/61.43 (491.4), **1 gap**, not sustained. **The highest sustained rate is 50 MS/s = 400 MB/s of CF32**,
  and the run stops there.
- **The same test with `CS16` on the wire, converted in the plugin:** 10, 15, 20, 25 MS/s sustained (25 → 25.00 measured,
  200 MB/s), 30 MS/s → 29.99 measured with **1 gap**, not sustained. **CS16 is slower than CF32 here** (25 against 50 MS/s):
  the halved USB traffic buys nothing on a link that already carries 400 MB/s, while the int16 → complex float32 conversion
  costs the host more than the radix-2 FFT does. The plugin keeps `CF32` and no conversion.
- **10 s of `iq` at 10 MS/s:** 24419 frames, 100 020 224 samples, 0 gaps, 0 x-discontinuities, mean 10.00 MS/s.
- **`trace` at 100 MHz center, 2 MS/s, FFT 4096:** 4096 bins, axis 99–101 MHz, maximum −41.9 dBFS (a live signal on the RX
  port).
- **Trace frames/s (`rfb serve --log-level info`, 30 s watch, only the trace stream watched):** 28.7 frames/s at 2 MS/s and
  30.0 frames/s at 50 MS/s, FFT 4096 — the bound of §3, the same at both rates. The server's own statistics line counts
  every frame the plugin delivers, `iq` included: 517 frames/s at 2 MS/s (488 blocks + 29 traces) and 12237 frames/s at
  50 MS/s.
- **Close during a read:** 43 ms, within 200 ms.