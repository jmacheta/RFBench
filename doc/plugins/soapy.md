# Plugin `soapy`: SDRs over SoapySDR: a receiver and a generator

An SDR receiver analyzer with a generator on one TX channel over the SoapySDR 0.8.1 C++ API. Tried on hardware: `lime`
(LimeSDR-USB, LimeSuite 23.11) and `plutosdr` (SoapyPlutoSDR 0.2.2, libiio 0.26; LibreSDR with an AD9363 and
Pluto-compatible firmware, §6). Written from the sources of their modules, **not tried on a device**: `rtlsdr`, `hackrf`, `airspy`,
`airspyhf`, `bladerf`, `uhd` (§7). The plugin is built only where CMake finds SoapySDR.
The release archives bring SoapySDR and the modules of the first two; the others come from the system (§7). On Windows their LimeSuite reaches the LimeSDR-USB through libusb and WinUSB, as Cypress does not
let others pass on the library behind Lime's own driver. It transmits only while the user holds the generator output on.

## 1. Identity and connection

- Address: `soapy:driver=<driver>[,serial=<serial>][,uri=<uri>][,addr=<addr>]`, e.g. `soapy:driver=lime`; `uri` is the plutosdr libiio
  context URI (§6a), `addr` the address of a USRP on the network. No other option; an unknown `?…` option is refused.
- **Only listed drivers are ever enumerated or opened** (one `enumerate("driver=<name>")` each, never unfiltered), so no
  other module opens a serial port or a device. A driver not in the list is `invalid_argument` before `Device::make`.
- Discovery returns `soapy:driver=…` plus `serial=`, `uri=` and, for `uhd`, `addr=` when the enumeration carries them; the label is the
  enumeration's `name` or `label`, plus the serial if it is not in it. Devices without serial and uri collapse into one entry.
- One `SoapySDR::Device` per open device.

## 2. The SoapySDR seam and safety

### Safety

The output is off unless switched on: opening, reading, closing and receive writes set up no transmit stream and write
nothing in the transmit direction, except that opening a plutosdr switches off what a killed process left (§6c). The
LimeSDR's TX ports are not cabled on the bench, so what leaves them is not measured.

### 2a. The `Soapy` interface

The plugin calls SoapySDR only through `Soapy` (`include/rfbench/plugins/soapy/soapy_api.hpp`): the real `SoapySdr` and
a fake (`tests/fake_soapy.hpp`), so unit tests need neither SoapySDR nor hardware. Failing calls return
`device::Result`, never a thrown driver exception. libiio attributes come through the same seam (§6f).

### 2b. Safety: transmit, and calibration

**Off** means: the TX thread joined, every TX gain element at its lowest (written first), the stream deactivated and
closed. It happens on `generator.output` off, close, a failed switch-on, a gain reading back more than 2 dB above the
written one, a TX stream error or no sample taken for 2 s, a failed receiver and a failed write. A fault switches the
output off and shows in `generator.fault`. **An off that fails is not off:** `generator.output` reads on, the fault says
"may still be on", switching on and TX writes are refused until an off succeeds. A killed process runs none of this (§6c).

**Switch-on** order: TX sample rate (the receiver's), TX LO, antenna, bandwidth, gain elements (read back), then
`setupStream` with `skipCal=true` and `activateStream`. Gains are lowest at every open. The TX LO is read back after
every write; more than 1 kHz off stops or ends the output.

**SoapyLMS7 quirks** (LimeSDR) the plugin works around:

- The receive filter is tuned for the TIA gain in force at that moment (on a changed bandwidth and on a tune below
  30 MHz or back) and stays so when the gain changes; tuned at the TIA's lowest, the higher gains read up to 6 dB low. The
  TIA is held at its top for those calls, so a level does not depend on the gain at the last tune.
- On LNAW between about 170 and 300 MHz a TIA step changes with the frequency (12 to 9 dB reads -4 to +8 dB, at any signal
  level) and by 2 dB within minutes. A level calibration is good there only at the gain it was made with.
- The receiver takes the TX synthesizer while both LOs are equal: the RX LO is rewritten after every TX LO write.
- Setting up TX while the two-channel receiver runs crashes the process: the RX stream is deactivated around switch-on.
- Both directions share the clock generator: the TX is always written the RX rate; after `rf.oversampling` (which
  re-applies the last TX rate) the RX rate is rewritten. Reconfiguring a two-channel receiver under a running TX mixes
  the channels until a sample-rate write restarts the streams.
- A sample-rate write restarts the receive stream, so switch-on or a rate change breaks the `iq` run.
- Off leaves the TX synthesizer powered until close (LO leakage remains). `PAD` is 0…52 dB (2 dB steps below 42),
  `IAMP` −12…12 dB relative to a value the TX filter tune sets (reads back differently after retunes).
- TX antennas `NONE`, `BAND1` (30 MHz–1.9 GHz), `BAND2` (2–2.6 GHz), picked by the user; `BAND1` at open. TX bandwidth
  5–40 and 50–130 MHz, empty until written.
- On USB 2.0 both directions together do not hold 10 MS/s (~5.5 each): underruns and `gap`. A dock can bring the device
  back on USB 2.0 after a reconnect (`lsusb -t` must show 5000M).

**The plutosdr's rate while transmitting.** SoapyPlutoSDR sends TX in 4096-sample buffers, one transfer each; above
2.5 MS/s the output drops out (USB cannot carry a second context for a cyclic buffer or the DDS). So with the output or
tracking on, the derived rate is at most 2.5 MS/s: a wider window is swept in steps, a waveform needing more is refused.
A sweep has at most 10,000 steps: a low fixed rate narrows the span. While the output is on, `receiver` `both` is refused when
the waveform needs more than the rate the two receivers hold together.
A fixed `rf.sample_rate` above is written as asked.

**Calibration.** SoapyLMS7 queues an RF calibration on `setupStream`, `setBandwidth`, `setAntenna` and `setFrequency`
and runs it in `activateStream` unless the stream was set up with `skipCal=true`, which the plugin always does; the cost
is no automatic DC/IQ correction (a DC spike at center). `calibrate_rx` (Lime only) runs `CALIBRATE_RX` on the stream's
channels with the bandwidth clamped to 2.5–120 MHz; it runs over the chip's internal loopback (nothing emitted,
unverified on the bench, which never runs it). It is refused while the output is on. `calibrate_tx` (Lime only) does the
same for the transmitter's LO leakage and image at its present frequency and gain, so it needs the output on. The LibreSDR's `calib_mode` is not
offered (unverified); the module has no calibration code.

### 2c. Open and close

Open reads identity, channels, ranges, lists, sensors and the current LO (outside the range: 100 MHz), and places the
default window (start = LO + guard of §3b, span 2 MHz, RBW 10 kHz) so the derivation keeps the device's LO; it **writes
nothing** (exception: a LibreSDR radio state outside `fdd`, §6f). No stream is set up: the first `acquire` writes rate
and bandwidth, sets up the stream (`skipCal=true`) and activates it. Gain and antenna are never set at open. Close
deactivates and closes the stream and `unmake`s the device, switching the output off; settings stay as the device holds
them. A close during `readStream` returns within 200 ms (reads are 50 ms slices).

## 3. Acquire: the `iq` and `trace` streams

One RX stream is delivered as two:

- **`iq`**: one frame per block, channel `rx[1]`, complex float (full scale 1.0) centred on the LO; `x` in s from the
  start of the stream run (restarts on a settings change); `rf.frequency` in the provenance is the center.
- **`trace`**: windowed radix-2 FFT of one block, `20·log10(|X[k]|/Σw)` dBFS (floor −300 dB), over exactly the sweep
  window `Grid{start, stop, P}`; zero span delivers the envelope against time (§3b step 7). At most 30 frames/s of
  stream time.

**Two receivers** (`receiver` = `both`; the LibreSDR over `ip:` only, §6f): the stream carries `rx[1]`/`rx[2]` and `trace[1]`/`trace[2]` on one
grid, sharing LO, rate, bandwidth and `detector`/`trace` settings (`trace[2].*` read-only). Gain, gain elements, antenna,
AGC, DC offset and IQ balance are per channel (`rx[2].` ids, labels `RX1`/`RX2`); values written are remembered per
channel and rewritten when the stream returns to it. Channels are labelled by receiver and antenna (`RX2 · LNAL`). A
recording takes both channels and the file plugin offers the same choice on playback.

**Overload.** |I| or |Q| ≥ 0.99 of full scale (CS16 divided by 2048 first) marks the frames `overload`. The trace is in
dBFS, not calibrated to the input, so the layer-2 input warning does not apply; `max_input_level` is information.

**Trace settings** (plugin-side, `shapes_data`): `sweep.points` (1–32768, default 1001, capped at the bin count),
`detector` (`peak` default, `neg_peak`, `sample` = middle bin, `rms` = power mean), `trace[1].mode` (`clear_write`,
`max_hold`, `min_hold`, `average` = power mean of the last `average_count` frames, 1–1000). Hold and average act on whole
frames and restart on a settings change.

**Stale samples.** After a frequency, gain, antenna or receive-chain write, and after each sweep step's retune, the
plugin takes the stream time and drops blocks before it + 1 ms (`getHardwareTime`). Without a stream time, it empties the module's
queue and drops the samples that were on their way (§7). A rate write restarts the LimeSDR's stream clock at 0 while its filter is still being tuned, so 0 is a time like any other.

A read shorter than a block is joined with the next ones.

**Gaps** set `gap` on the next frame and advance `x` by the lost time: `SOAPY_SDR_OVERFLOW`; a jump of `time_ns`
(SoapyLMS7 drops old packets silently, the timestamp is the only sign); without `time_ns` (plutosdr), delivered time
falling over 0.25 s behind the host clock (accounting restarts every 60 s, so losses under ~0.4 % are not seen).

Other stream errors map to `device::Error`; no sample for 2 s ends `acquire` with `timeout`. When the next `acquire`
brings no sample either, the device is lost (`disconnected`): an unplugged LimeSDR is only silent, and its handle stays dead
when it is back. `close` returns at once,
`pause` leaves the stream, `idle` deactivates it until the next `acquire`. A write changing a `shapes_data` value raises
the settings sequence once. `acquire` reads sensors at most once per second and reports changes.

### 3a. Commands per open, per write, per frame and per poll

| Open | Write | Frame | Poll |
| --- | --- | --- | --- |
| reads only: identity, ranges, lists, corrections, clocking, settings, sensor lists, libiio probes | one set per entry, read back; a window write derives and writes frequency, rate, bandwidth once; a stream rebuild only for `receiver` | one `readStream` per block (stepped: retune, drop, read per step) | each sensor once per second |

### 3b. The sweep window: LO placement and derivation

`sweep.start/stop/center/span` and `rbw` are what the user writes; `rf.frequency` and `trace.fft_size` result; rate and
bandwidth result while their autos are on. One derivation per write:

1. **Coupling.** Entries act in order on (center, span); out-of-range values are `coerced`; a start above stop
   collapses the window onto the written edge (all entries `coerced`); a negative span is rejected.
2. **Guard and usable band.** `guard = 150 kHz + 8·rbw/ENBW` (10 kHz instead of 150 for `rtlsdr`, `airspy`, `airspyhf`) keeps the LO leakage (above the floor out to ~100 kHz) out
   of the window. Usable band of a capture: 0.8 × rate; `span + guard ≤ 0.4·rate`.
3. **LO outside the window**: `start − guard`, else `stop + guard`, else the entries are rejected. It never goes into a gap of the tuning
   range, in no step of a sweep either.
4. **Rate and bandwidth.** `f_min = max(2(span + guard)/0.8, 256·rbw/ENBW)` (plutosdr: the RBW term stops at 8 MS/s);
   the smallest achievable rate ≥ min(f_min, max). Bandwidth: smallest achievable ≥ rate (plutosdr's discrete list);
   a filter that will not tune is retried 1.2× wider. **With `rf.sample_rate.auto` off** the fixed rate is used, the span
   is coerced to `0.4·rate − guard` and there is no stepped sweep; a plutosdr rate the link cannot carry loses samples (section 5).
   With `rf.bandwidth.auto` off the fixed filter is used, not constraining window or rate. Writing a rate or bandwidth
   turns its auto off.
5. **FFT size** N = power of two nearest `ENBW·rate/rbw` (256–16384); the resolved RBW = ENBW·rate/N is read back. ENBW:
   rectangle 1.0, hann 1.5, blackman_harris 2.0.
6. **Write** `setFrequency`, `setSampleRate`, `setBandwidth`, read all back. `ref_level` and `display.range` move the axis
   only.
7. **Frames.** The bins inside `[start, stop]` are combined by the detector into `P = min(sweep.points, M)` points (a
   window narrower than a bin: the nearest bin). **Zero span**: the LO sits `guard` below the center; one level per block
   for `sweep_time·rate/N` blocks, then one frame over time; no `iq` frames.
8. **Wide windows** (`span > 0.4·rate_max − guard`) are swept in LO steps and stitched into one frame (≤ 32768 points,
   else the RBW is coerced up); `iq` delivers nothing; progress is reported and the stop checked per step. Every 100 ms the
   steps done so far are delivered (`swept`). Step rate:
   the device's highest, 8 MS/s on plutosdr, 30.72 MS/s on two LimeSDR channels, the limits of §7. Each step's LO sits at least 6 MHz
   below its sub-window when the rate allows (the LimeSDR's noise floor within a few MHz of the LO is biased and shows as
   seams), else `guard`; every step reads one block per channel. Every write and step drops 1 ms of stale samples (a
   LimeSDR step carried the retune up to 0.3 ms after `setFrequency`). A plutosdr step also drops 5 buffers of 2 ms
   (no stream time; the stream is set up with `bufflen` ≈ rate/500, redone after a rate write).

## 4. Schema

Ranges and lists come from the device at open; out-of-range writes are coerced. Both drivers share ids, labels, units and
tags. `shapes_data`: window, trace settings, gain, antenna, receive chain, `receiver` — not `ref_level`,
`display.range`, the autos' flags, clocking and sensors.

| Id | Type, unit | Range / choices | Tag | Driver |
| --- | --- | --- | --- | --- |
| `sweep.start`, `.stop`, `.center`, `.span` | Hz | device range; span ≥ 0 | `spectrum.*` | both |
| `sweep.points` | int | 1–32768 | `spectrum.points` | both |
| `rbw` | Hz | §3b step 5 | `spectrum.rbw` | both |
| `enbw_ratio` | real | read only, 1: the RBW is the window's noise bandwidth | `spectrum.enbw_ratio` | both |
| `detector`, `trace[1].mode`, `.average_count` | choice, choice, int | §3 | `spectrum.detector`, `.trace_mode`, `.average_count` | both |
| `sweep_time` | s | 0.01–600 (zero span) | `spectrum.sweep_time` | both |
| `ref_level`, `display.range` | dBFS, dB | default 0, 100 | `spectrum.ref_level`, `.display_range` | both |
| `rf.frequency` | Hz, read only | derived LO (first step's) | `iq.center` | both |
| `rf.sample_rate`, `.auto` | Hz, bool | device range | `iq.sample_rate` | both |
| `rf.bandwidth`, `.auto` | Hz, bool | device ranges | | both |
| `receiver` | choice | `rx1`… , `both` (Lime with 2) | | ≥2 channels |
| `rf.oversampling` | int | 0 (auto), 1, 2, 4, 8, 16, 32; a ratio the chip cannot run (32 at 10 MHz) is rejected and the old one restored | | Lime |
| `rf.gfir` | bool | digital low-pass following the bandwidth | | Lime |
| `rf.dc_offset_mode` | bool | | | Lime (absent on LibreSDR firmware) |
| `rf.dc_offset.re/.im`, `rf.iq_balance.re/.im` | real | chip units (DC quantised) | | Lime |
| `rf.iq_tracking` | bool | absent on LibreSDR firmware | | plutosdr `ip:` |
| `agc.mode` | choice | plutosdr: `manual`, `slow_attack`; over `ip:` also `fast_attack`, `hybrid`. Others: `manual`, `automatic`, and the gains apply to `manual` | | where the module has one |
| `clock.source`, `.reference_rate`, `.master_rate` | choice, Hz, Hz | master rate read only; reference rate reads 0 on `internal` | | Lime |
| `rf.freq_correction` | real | libiio `xo_correction`, not ppm: reads 4e7, accepts only ±2 around it; runtime only | | plutosdr `ip:` |
| `rf.ppm` | ppm | −1000…1000, correction of the reference; the module takes whole ones | | rtlsdr |
| `rf.bias_tee` | bool | supply voltage on the antenna port; `preset` switches it off | | §7 |
| `rf.digital_agc` | bool | the RTL2832's gain control after the converter | | rtlsdr |
| `rf.rssi` | read only | the device's own unit, uncalibrated | | plutosdr `ip:` |
| `gain`, `gain.<element>`, `antenna` | dB, dB, choice | per device; element ids lowercased, clashes suffixed | | both |
| `rx[2].*`, `trace[2].*` | | only with both receivers | | Lime, plutosdr `ip:` |
| `trace.fft_size`, `trace.window` | int read only, choice | `rectangle` (default), `hann`, `blackman_harris` | | both |
| `max_input_level` | dBm, read only | 10 (LimeSDR data sheet), 2.5 (AD9361 absolute maximum), §7 | `device.max_input_level` | both |
| `status.*`, `info.*` | read only | sensors the device lists (`temperature`, `clock_locked`, `lo_locked`, xadc voltages, `receiver_fault`), driver/hardware, serial and name where the device has its own, `info.hw_serial`, `.fw_version` | | per device |
| streams `iq`, `trace` | | | | both |
| actions `calibrate_rx`, `calibrate_tx` | not cancellable, no result | §2b | | Lime |

Groups: `input` (`receiver`, `antenna`), `frequency`, `bandwidth` (rate, bandwidth, oversampling, gfir, trace),
`amplitude` (gain, AGC), `status` (shown in Setup), `generator`. On the LimeSDR-USB `info.serial` is the
`boardSerialNumber`. `rf.sample_rate` writes need no stream rebuild.

**Not offered:** LimeSDR test signals, chip config files, register access, GPIO, hardware time; LibreSDR FIR
decimation, other antenna ports, loopback/BIST, external clock, its second channels over `usb:`.

## 4a. Generator

Present when the driver reports a TX channel. Settings are held while off and written at switch-on; while on they apply at
once. No level in dBm (no absolute calibration).

| Parameter | Meaning |
| --- | --- |
| `generator.output` | off at every open; applied last in a write |
| `generator.channel` | `tx1`, `tx2`; writing another one switches the output off |
| `generator.tracking` | follows the receiver's sweep; frequency, offset and waveform do not apply |
| `generator.frequency`, `.offset` | carrier = TX LO + offset (default 100 kHz, so LO leakage stands apart) |
| `generator.digital_level` | peak against full scale, −90…0 dBFS, default −6 |
| `generator.waveform`, `.mod_rate`, `.depth`, `.deviation`, `.spacing` | `cw`, `am`, `fm`, `two_tone` |
| `generator.gain.<element>`, `.antenna`, `.bandwidth` | the driver's TX controls |
| `generator.underruns`, `.fault` | read only |

The TX runs at the receiver's rate; a waveform reaching past 0.4 × rate from the LO is refused, also for a later receive
write that lowers the rate. Underruns are `SOAPY_SDR_UNDERFLOW` answers plus a host-clock estimate (10 ms late), so short
gaps are not seen.

### Tracking

With tracking on, `trace` is the response between TX and RX, stepped (§3b step 8) at a rate both hold: 2.5 MS/s
(plutosdr), 10 MS/s (LimeSDR); needs a span and automatic rate. Each step sends one tone per read bin (Newman phases,
rectangular FFT, so `trace.window` does not apply); the TX LO stands apart from the RX LO so leakage falls outside the
bins. A step whose group of 8 bins reads 10 dB or more below the previous sweep (lost TX samples) is captured once more.
Writing `generator.tracking` switches the output off; only `generator.output` switches it on; it goes off when the sweep
stops. Levels are dBFS; a device's gain is the difference to a stored through ([trace math](../measurement.md#trace-math)).

## 5. Tests

- Unit tests `rfbench_ut_soapy` (suites `Soapy`, `Generator`, `Tracking`) run on the fake, including that no transmit call
  happens with the output never on.
- Hardware tests `rfbench_hw_soapy` (`SoapyHardware`, `LimeTransmit`, `PlutoHardware`, `PlutoTransmit`), per
  [bench rules](../development/hardware_bench.md): LimeSDR inputs terminated; `PlutoTransmit` needs
  `libresdr_loopback_<dB>db` and keeps TX attenuation ≥ 40 dB.

**Measured limits.**

- LimeSDR-USB, `CF32` sustains 50 MS/s (400 MB/s), 61.44 MS/s loses samples on this link (USB and driver, not the host);
  `CS16` only sustains 25 MS/s, so the plugin uses `CF32`. Two channels hold 2 × 30.72 MS/s; 2 × 61.44 drops inside
  blocks. While LimeSuite holds different frequencies for the two receivers it parks the shared LO between them (0.3 s a
  step) and can leave a digital shift in the one not tuned: with both received the wrapper gives them one frequency by the
  `RF` component (not below 30 MHz), with one it takes the other's away and clears the shifts. Filters of 30–34 MHz sometimes fail to tune (CGEN).
- LimeSuite does not tune the receive LO to exactly 1200 MHz, its own start value: no error, no lock, the old frequency. The
  wrapper asks for 1 Hz more, also at open. No other such value on a 5 MHz grid from 30 MHz to 3.8 GHz; the TX has none.
- LibreSDR, one receiver, CF32 = CS16: 6 MS/s without a gap over USB (8 asked delivers 7.4), 20 MS/s over Ethernet (25
  asked delivers 23.4–24); both receivers over Ethernet 8 MS/s each. Stepped sweeps take 8 MS/s as each step reads
  one block. TX drop-outs: ~0–1 % at 3 MS/s over USB, much worse above; 2.5 MS/s nearly clean.
  Tracking through 25 dB: per-point deviation ~0.02–0.08 dB over 5 min.

## 6. The `plutosdr` driver (LibreSDR)

Everything above holds; only the differences follow.

### 6a. Address and discovery

- `soapy:driver=plutosdr,uri=<uri>` with `usb:x.y.z` or `ip:libre.local`. `serial` is accepted but ignored by the module.
  Discovery lists the unit once per transport (label names it; no serial, no `name`).
- The first enumeration takes ~1.6 s (USB scan after a 500 ms sleep, network scan); the module caches results for the
  process, so an unplugged unit stays listed until restart. Enumeration never calls `make`.
- SoapySDR's own `make` would replace the URI with that of the first unit the module ever found, so a unit on both transports
  opened over USB whichever was asked for: the plugin calls the module's factory itself.
- A write of the sample rate takes 0.8 to 4.4 s, also of the one it has: the plugin leaves out a repeated one. It sets both
  directions and both channels.
- **One plutosdr device per process**: the module keeps one static libiio context; a second open is `busy`.

### 6b. Schema from the device's ranges

LO 70 MHz–6 GHz; rate 521 kS/s–61.44 MHz (below 25/48 MS/s the module asks for ×8 decimation the LibreSDR does not do,
so it would run 8 times faster than read back); bandwidth list 0.2, 1…10 MHz; gain 0–73 dB, element `PGA`; one antenna
`A_BALANCED`; one channel; no `info.serial` (`info.hw_serial` over `ip:`).

### 6c. Calibration and safety

The module has no calibration code; its only TX-direction write at `make` is the TX port select (nothing emitted). RX
`setupStream` powers only the RX LO. TX gain `PGA` 0…89 dB, 0 = 89 dB attenuation. **A killed process leaves** the TX LO
powered at the last gain (only LO leakage once the buffer is gone) until the next open, which writes the lowest gain and
sets up and closes a TX stream, powering the TX LO down.

### 6d. Streams, formats and gaps

The module reads CS16 (12-bit, full scale 2048) and converts; the plugin converts `CS16` itself (÷2048). The plutosdr
keeps `CF32`. The module never reports overflow and sets no stream time, so losses are found by the host clock only.

### 6f. libiio attribute access

**Second channels.** The module knows one receiver and one transmitter, but the LibreSDR's firmware runs the AD9361 with
two of each (four converter channels on `cf-ad9361-lpc` and `cf-ad9361-dds-core-lpc`). Over `ip:` the plugin streams RX2,
both receivers and TX2 itself through its own libiio context, and sets gain, AGC and RSSI on `voltage1`; LO, rate and
bandwidth are common to both channels. TX2 keeps its gain from the unit's start (−10 dB) until something lowers it: the
open sets both transmitters to their lowest.

The module's settings calls are empty, so `agc.mode` (all four), `xo_correction`, RSSI and `ensm_mode` use the plugin's
own libiio context, resolved by `dlopen` (no libiio development package needed; a missing symbol or context only removes
the parameters). **Only `ip:` can carry a second context**: creating a USB context resets the device's pipes and breaks
the module's stream, so over USB these parameters are absent.

| Function | Attribute (`ad9361-phy`) |
| --- | --- |
| AGC mode | `voltage0` `gain_control_mode` |
| Frequency correction | device `xo_correction` |
| RSSI | `voltage0` `rssi` (not `in_voltage0_rssi` of `cf-ad9361-lpc`) |
| Radio state | device `ensm_mode` |

The LibreSDR firmware lacks `bb_dc_offset_tracking_en`, `rf_dc_offset_tracking_en` and `quadrature_tracking_en`; an
attribute that reads as nothing makes its parameter absent. An AD9361 outside `fdd` delivers constant data without any
error (two programs using the unit over `ip:` and `usb:` leave it in `alert`): the open over `ip:` writes `fdd` back with
a warning; otherwise `status.receiver_fault` reports it, and opening over `ip:` restores it.

## 7. The other drivers

Taken from the sources of the modules and libraries. Nothing here was tried on a device.

| Driver | Highest rate by itself | Max input | Bias tee | Peculiarities |
| --- | --- | --- | --- | --- |
| `rtlsdr` | 2.4 MS/s, above it the USB link loses samples | not known | `biastee` | no rates between 300 and 900 kS/s; transfers of 8192 samples, so that a retune passes quickly |
| `hackrf` | 20 MS/s | −5 dBm | `bias_tx` | receives only: the generator is not offered, as it would stop the receiver; gains on their steps of 8, 14 and 2 dB |
| `airspy` | the device's | +10 dBm | `biastee` | gains are steps 0–15 without a unit; a few fixed rates |
| `airspyhf` | the device's | +10 dBm | | tunes to 31 MHz and from 60 to 260 MHz; no bandwidth; gains only with a library that has them |
| `bladerf` | 30.72 MS/s | not known | `biastee_rx` (2.0) | generator; two receivers one at a time |
| `uhd` | 25 MS/s | −15 dBm | | generator; two receivers one at a time |

A higher fixed `rf.sample_rate` is written as asked. A rate or bandwidth between those the device has goes to the nearest.

- **Settings that are only remembered.** The modules of `rtlsdr`, `hackrf`, `airspy` and `airspyhf` answer with what they were last
  told, and after opening with start values the device never got. The open writes nothing; the first run sends the frequency, the
  gain mode and the gains that are shown. Gains go out on the element's own steps, so that what reads back is what the device took.
  The R820T of an RTL-SDR takes the nearest of its 29 gains, up to 1.5 dB beside the number.
- **After a retune** the `rtlsdr` drops two transfers by its stream time, which counts the samples that reached the computer. `hackrf`,
  `airspy` and `airspyhf` have no stream time: their queue is emptied, then 131072 samples (`airspyhf` 8192) are dropped, 6.5 ms a step at
  20 MS/s.
- **Not offered:** direct sampling, offset tuning and test mode of the RTL-SDR, sample packing of the Airspy, loopbacks and triggers of
  the bladeRF, two channels in one stream, the time and clock inputs of a USRP beyond `clock.source`.
- **Never send** (bladeRF settings): `reset`, `erase_stored_fpga`, `flash_firmware`, `flash_fpga`, `jump_to_bootloader`, `load_fpga`,
  `trim_dac`. They erase or replace what the unit starts from, or its factory calibration.
- Discovery of `uhd` asks the network, and loads the firmware of a USRP B2xx into its memory.

**Where the modules come from.** With the SoapySDR of the system, from its directory. The `rfb` of a release archive brings its own
SoapySDR and looks for the modules of these six where Linux distributions install them (`/usr/lib/<architecture>/SoapySDR/modules0.8`,
`/usr/lib64`, `/usr/lib`, `/usr/local/lib`). Other places go into `SOAPY_SDR_PLUGIN_PATH`. The archives do not hold them: librtlsdr and UHD
are under the GPL.
