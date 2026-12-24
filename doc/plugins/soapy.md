# Plugin `soapy`: SDRs over SoapySDR (LimeSDR first): a receiver and a generator

The plugin is an SDR receiver with a generator on TX channel 0, over the SoapySDR C++ API, so the LimeSDR and later other SDRs share one
plugin; its driver list carries the `plutosdr` driver too (§6), whose bench unit is the **LibreSDR** (AD9363,
Pluto-compatible firmware).
The LimeSDR bench unit is a **LimeSDR-USB** (USB 3.0, `1d50:6108`, LimeSuite 23.11, SoapySDR 0.8.1). Facts come from the
installed headers (`/usr/include/SoapySDR`, 0.8.1), the SoapySDR/LimeSuite API model and the SoapyPlutoSDR sources (§6);
a fact that only a measurement can settle is listed in the "Bench measurements" subsection of §5 and of §6. It transmits only while the user holds the generator's
output on (§2b, §4a).

## 1. Identity and connection

- SoapySDR, the C++ `SoapySDR::Device` interface (0.8.1). The plugin links the import target `SoapySDR` and is built only
  when `find_package(SoapySDR CONFIG QUIET)` finds it (`plugins/CMakeLists.txt`); CI, which has no SoapySDR, builds the rest
  without it.
- Address: `soapy:driver=<driver>[,serial=<serial>][,uri=<uri>]`, e.g. `soapy:driver=lime` or
  `soapy:driver=lime,serial=0009070602503135`. `driver` selects the SoapySDR driver to open; `serial` picks one unit when a
  driver has several; `uri` is the plutosdr locator, the libiio context URI of the unit (§6a). The plugin defines no
  other address option; `open` returns `Error{Code::invalid_argument}` naming the first option of an address that has any.
- **Discovery enumerates only the drivers in the plugin's list** (`lime` and `plutosdr`, §6), one
  `SoapySDR::Device::enumerate("driver=<name>")` per driver — never an unfiltered `enumerate()` — so no other module opens
  a device (the LibreCAL and the ST-Link stay untouched) and no serial port is opened. **Only drivers in the list are
  opened**: an address whose `driver` is not in the list is `invalid_argument` before any `SoapySDR::Device::make`, so no
  other module's device is ever reached through an address either. The list is the plugin's own; an address cannot widen it.
  Each enumerated device becomes `Found{address, label, serial, in_use}`: the address is `soapy:driver=<driver>` plus
  `,serial=<serial>` when the enumeration carries a serial and `,uri=<uri>` when it carries one (§6a); the label is the
  enumeration's `name` plus the serial, or its `label` when it carries no `name` (§6a); `in_use` is true when the address is
  in `DiscoveryContext::open`. A device without a serial and without a uri is listed by its driver address (no `serial=` or
  `uri=` part); two such devices of one driver then collapse into one entry.
- The bench unit (read on 2026-12-11): `driver=lime, label=LimeSDR-USB [USB 3.0] 9070602503135, media=USB 3.0, module=FX3,
  name=LimeSDR-USB, serial=0009070602503135`. Native stream formats include `CS16` and `CF32`.
- One unit per address. The plugin holds one `SoapySDR::Device` per open device; SoapySDR's `Device::make`/`unmake` pair is
  matched in the device's destructor.

## 2. The SoapySDR seam and safety

### Safety

The output is off unless switched on. Opening, reading, closing and every receive write leave it off; a driver gets no
stream set up and nothing written in the transmit direction until then, with one exception: opening a plutosdr device
switches off what a killed process left (§6c). The generator, its off paths and what stays unverified are in §2b and §4a.
The LimeSDR's TX ports are not cabled on this bench ([bench rules](../development/hardware_bench.md)), so its transmit
part is verified on the device by read-backs, states and the received chip test signal (§5); what leaves the TX ports
is **not measured**. Every hardware test has a time limit and closes its
stream on every path, also on failure; a test that transmits switches the output off and reads it back in its teardown.

### 2a. The `Soapy` interface

The plugin calls SoapySDR only through the abstract interface `Soapy` (`plugins/soapy/src/include/rfbench/plugins/soapy/soapy_api.hpp`), one real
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
- stream: `setup_stream(direction, format, channels, kwargs)`, `activate_stream`, `deactivate_stream`, `read_stream` (a
  buffer list — one buffer per stream channel, as SoapySDR's `readStream` takes; its `StreamRead` carries the SoapySDR
  result, `flags` and `time_ns`), `stream_time_ns`, `close_stream`;
- frontend corrections (§4): `has_dc_offset_mode`/`get_dc_offset_mode`/`set_dc_offset_mode`,
  `has_dc_offset`/`get_dc_offset`/`set_dc_offset` and `has_iq_balance`/`get_iq_balance`/`set_iq_balance` (the offsets
  and balances are `std::complex<double>`, as SoapySDR carries them);
- gain mode: `has_gain_mode`/`get_gain_mode`/`set_gain_mode`;
- clocking: `list_clock_sources`, `get_clock_source`/`set_clock_source`, `get_reference_clock_rate`/
  `set_reference_clock_rate`, `get_master_clock_rate`;
- settings: `read_setting(direction, channel, key)`/`write_setting(direction, channel, key, value)` and the
  device-level `read_device_setting(key)`/`write_device_setting(key, value)`; the reads answer `std::nullopt` when the
  driver throws or carries no such setting;
- sensors: `list_sensors()` and `list_sensors(direction, channel)`, `sensor_info(...)` (a `SoapySensorInfo`: the
  type, the unit and the name the device reports) and `read_sensor(...)` for both levels; a read that throws answers
  `std::nullopt`;
- libiio attributes (§6f): `iio_device_attr_read`/`iio_device_attr_write` and
  `iio_channel_attr_read`/`iio_channel_attr_write`, keyed by the libiio device and channel names; a read answers
  `std::nullopt` and a write an `Error{Code::unsupported}` when the plugin holds no libiio context or the attribute is
  absent.

`SoapySdr` wraps one `SoapySDR::Device*` (from `Device::make(Kwargs{"driver":..., "serial":...})`). It never calls
`Device::make` for TX; `writeStream` and `SOAPY_SDR_TX` come only from the generator (§4a). The libiio methods delegate
to an `IioAccess` (§6f) the wrapper holds for a plutosdr device on the Ethernet transport; for every other device they
answer "no context".

### 2b. Safety: transmit, and calibration

**Off** means: the TX thread joined, every TX gain element at its lowest, the TX stream deactivated and closed (where the
driver powers the TX LO down). It happens on a write of `generator.output` off, on `close` and the destructor, on a failed
switch-on, when a gain reads back more than 2 dB above the one written (above 0 dB when less than 0 dB was written), on a TX stream error or a stream that takes no
sample for 2 s, on a failed or lost receiver, and on a `write` that fails. A fault switches the output off by itself and
shows in `generator.fault`. The gain is written first, so the output is muted whatever the stream calls do afterwards.
**An off that fails is not off:** when a step of it fails, `generator.output` reads on and `generator.fault` reads
"switching off failed: <reason>; the output may still be on", after a commanded off as after one of the transmit thread.
Switching on and writes of the frequency, the offset and the gains are refused with that text until an off succeeds; each
off, `close` and the destructor try again, and a success clears the fault. A killed process runs none of this: what it leaves is in §6c.

**Switch-on** order: the TX sample rate (the receiver's), the TX LO, antenna and bandwidth, every gain element written and
read back, then `setupStream` with `skipCal=true` and `activateStream`. The gains are the lowest at every open.
The TX LO is read back after every write of it; more than 1 kHz off the request (the synthesizer steps of the AD9363 and
the LMS7002M are below 30 Hz) stops the switch-on, or switches a running output off.

**SoapyLMS7 (LimeSuite 23.11) with the transmitter**, as the LimeSDR behaves and what the plugin does about it:

- The receiver takes the transmitter's synthesizer while both LOs are equal and returns to its own, stale one when the
  transmitter moves away: the plugin writes the RX LO again after every write of the TX LO.
- Setting up the TX stream while the two-channel receiver runs crashes the process: the RX stream is deactivated around
  every switch-on.
- A receiver set up with another channel set under a running transmitter mixes the two channels until a sample-rate write
  restarts the streams: the rate write of the derivation every stream rebuild runs does that.
- The two directions share the clock generator: a TX rate that differs from the RX rate moves the RX rate. The
  transmitter is always written the receiver's rate, and after an `rf.oversampling` write — which re-applies the last TX
  rate, also with the output off — the plugin writes the RX rate again.
- A sample-rate write restarts the receive stream, so a switch-on or a rate change breaks the `iq` run (the settings
  sequence rises with it).
- **Off** is the TX gain elements at their lowest and the stream closed. The TX synthesizer and the TX channel stay
  powered until the device is closed, so LO leakage at the lowest gain remains.
- The `PAD` element (0…52 dB) has steps of 2 dB below 42 dB and 1 dB above. The `IAMP` element (−12…12 dB) is relative
  to a value the TX filter's tune sets: its lowest step is between −6 and −15 dB, and a lower request reads back as that
  step. A change of the sample rate or the TX bandwidth retunes the filter, after which `IAMP` can read differently.
- TX antennas are `NONE`, `BAND1` (30 MHz…1.9 GHz) and `BAND2` (2…2.6 GHz); the driver does not follow the frequency,
  the user picks. `BAND1` is selected at open.
- `generator.bandwidth` (5…40 and 50…130 MHz; a value between goes to 50 MHz) reads empty until it is written: the
  driver then sets the filter from the sample rate.
- On a USB 2.0 link the two directions together do not hold 10 MS/s (about 5.5 MS/s each); `generator.underruns` counts
  and the receiver's frames carry `gap`.
  A dock can bring the LimeSDR back on USB 2.0 after a reconnect; `ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap`,
  `ALimeSdrTraceFrameShowsTheTestToneAtItsFrequency`, `ALimeSdrTracesAWindowWiderThanOneCapture` and
  `ALimeSdrMimoDeliversBothChannels` then fail (seen 2026-12-23): `lsusb -t` must show it at 5000M.

**The plutosdr's rate while transmitting.** SoapyPlutoSDR 0.2.2 sends the transmit stream in buffers of 4096 samples, one
libiio transfer each, whatever is asked for. Above 2.5 MS/s the link does not keep them coming and the output drops out
(§6, "Bench measurements"), and USB carries no second libiio context for a cyclic buffer or the chip's DDS. So while the
output is on, and while the generator tracks (§4a), the derived rate is at most `plutosdr_tx_rate_hz` = 2.5 MS/s: a wider
window is swept in steps (§3b step 8), the `iq` stream is at most that wide, and a waveform that needs more is refused. A
fixed `rf.sample_rate` above it is written as asked. Switching the output off gives the rate back.

The unit tests (`ASoapyMakesNoTransmitCall` for the lime fake, `ASoapyPlutoMakesNoTransmitCall` for the plutosdr fake,
§6e) assert that with the output never switched on the fake saw no transmit call (on the plutosdr, only the switch-off at
open) and that every stream it set up carried `skipCal=true`.

**Calibration.** SoapyLMS7 (LimeSuite 23.11, `SoapyLMS7/Settings.cpp` and `Streaming.cpp`) queues a calibration of the
channel with component `RF` in four calls: `setupStream`, `setBandwidth`, `setAntenna` and `setFrequency`. It runs the queue
in `activateStream` (`Calibrate(dir == SOAPY_SDR_TX, ch, bw, 0)`, Streaming.cpp:250) unless the stream was set up with the
argument `skipCal=true`. The LMS7002M RX calibration uses the chip's internal TX-to-RX loopback, so the plugin sets up every
stream it creates with `skipCal=true` and no calibration runs; the calls still queue, `skipCal` only stops them running. The
cost is no automatic DC offset and IQ imbalance correction: a DC spike at the center of the trace is expected. `setSampleRate`
and `setGain` queue no calibration. The `plutosdr` module carries no calibration code at all — no RX call of the plugin
triggers one (§6c).

**The `calibrate_rx` action.** The streams keep `skipCal=true` — no calibration runs at open or at a stream
activation — but the user can start one explicitly: the action `calibrate_rx` (Lime only, §4) writes the setting
`CALIBRATE_RX` on every channel of the stream — both when `rf.mimo` is on (§4) (`writeSetting(SOAPY_SDR_RX, channel,
"CALIBRATE_RX", bw)`, SoapyLMS7/Settings.cpp:1026-1034), which calls `lms7Device->Calibrate(false, channel, bw, 0)`; `bw` is the current
`rf.bandwidth` clamped into the `CALIBRATE` setting's range 2.5–120 MHz (SoapyLMS7/Settings.cpp:976-979; the floor is
the one `activateStream` itself uses, Streaming.cpp:249).
Whether the calibration emits on a TX port: the SoapyLMS7 sources only show the call into the LimeSuite core, whose
`Calibrate` is not in the module's source tree; the RX calibration of the LMS7002M runs over the chip's internal
TX-to-RX loopback (§2b above), so nothing leaves the chip — **unverified on the bench**: the bench tests never run the
action, and this document marks it so. The action is not cancellable (it
finishes in well under a second) and returns no values. It is refused (`busy`) while the output is on. The LibreSDR's `calib_mode` is **not offered**: its name and
trigger semantics come only from the AD wiki, which could not be fetched, so they are **unverified**, and the module
carries no calibration code — whether the LibreSDR offers a calibration is an open question.

### 2c. Open and close

`open_soapy(std::unique_ptr<Soapy> sdr, device::Host &host, device::Progress &progress, device::Clock const &clock,
std::string const &stream_format = "CF32", std::string const &driver = "")` builds the device (the driver, serial and uri are already in the `Soapy`:
`make_soapy_sdr` passes them to `SoapySDR::Device::make`, and `open` matches the address keys there). `stream_format` is
the wire format of the RX stream the driver uses (§6d); the default is the format both drivers keep.
`driver` is the SoapySDR driver the device was made with; it selects `max_input_level` (§4).

1. Read identity (`driver_key`, `hardware_key`, `hardware_info`); the serial and name from `hardware_info`.
2. `num_channels(SOAPY_SDR_RX)`; the plugin receives on channel 0 (`channel` parameter, §4).
3. Read the ranges and lists the schema needs: `frequency_range`, `sample_rate_range`, `bandwidth_range`, `gain_range`
   (overall), `list_gains`, `list_antennas`, and `gain_range` per element.
4. Read the current frequency, replacing one outside its range with 100 MHz, and place the default window around it —
   start = LO + the §3b guard, span 2 MHz, RBW 10 kHz — so the derivation of §3b keeps the LO the device holds exactly
   (`lo = start − guard`, §3b step 3): the open writes no `setFrequency` (device model §4) and the LO stays where the
   device holds it across open and close. The derivation runs host-side only (no device call) for the center, span, FFT
   size and the stepped flag; until the first acquisition writes the rate (§2c), `rf.sample_rate` shows the device's held
   rate while `trace.fft_size` is the derived one.
5. Read every setting back (§4); the settings sequence starts at 1; `Schema::device_label` is `<name> <serial>`.

The open sets up no stream: the first `acquire` writes the rate and the bandwidth the window derives and runs
`setup_stream(SOAPY_SDR_RX, stream_format, {channel}, {skipCal: "true"})` — the channel set `{0, 1}` when `rf.mimo` is on
(§4) — + `activate_stream` (§2b, §3) — SoapyLMS7 needs
the rate configured before `activateStream` — and the read block is the FFT size (§3); buffers are allocated there.

`open` reports `busy_until` around the whole initialize and checks `progress.stop_requested()` at the start, so a hung open
is cancellable. A failure at any step closes what was opened and returns the mapped `Error`.

**Open classification (device model §4: open reads only; close ends the session).** Open writes nothing at all:
identity, channels, ranges, lists and the current frequency are read (the one exception: a LibreSDR radio state outside
`fdd`, §6f), and the frequency read becomes the window start's
reference (step 4). The rate and the bandwidth the window derives go with the acquisition that needs them (§2c above, §3):
the plugin cannot work at whatever sample rate the device happens to run at — the derived rate must fit the USB link (a
rate above the link's safe maximum corrupts the stream) — but that is the acquisition's business, not open's. Gain and
antenna are never set at open; the device's values are read.

**Close.** The destructor deactivates and closes the stream (`deactivate_stream`, `close_stream`) and `unmake`s the device.
It makes no blocking wait, so `close` during a `readStream` returns within 200 ms (§3: the read is in slices with a short
timeout and checks `stop_requested()`; the destructor's `close_stream` ends it); a `close` during the *first* `acquire`
waits for the stream setup the acquisition runs before its first read (§2c), so the 200 ms guarantee is scoped to a
running `readStream`. Close switches the output off when it was on and otherwise writes nothing (device model §4): the LO, the rate, the bandwidth,
the gains and the antenna stay as the device holds them — open changed none of them.

## 3. Acquire: the `iq` and `trace` streams

The device measures one RX stream; the plugin delivers it as two streams from the same read.

- **`iq`** (kind `iq`): one frame per read block, channel `rx[1]`, `std::vector<std::complex<float>>` of the block's samples
  (full scale 1.0), centred on the LO. `x` is a `Grid` in `s` measured from the start of the stream run: block *k* covers
  `[k·N/f, (k+1)·N/f]` where `N` is the block size and `f` the sample rate; on a settings-sequence change the stream restarts
  and `x` starts again at 0 (device model §6.3). The frame says its center — the LO — through `rf.frequency` in its
  provenance (§3b).
- **`trace`** (kind `trace`): the FFT magnitude of one block, channel `trace[1]`, unit `dBFS`, `x` a `Grid` in `Hz` that is
  exactly the sweep window: `Grid{start, stop, P}`. The block is windowed (`trace.window`), a radix-2 FFT of size
  `trace.fft_size` (a power of two) is taken, and the magnitude is `20·log10(|X[k]| / Σw)` where `Σw` is the window's
  coherent gain, so a unit-amplitude tone reads 0 dBFS; magnitudes are floored at −300 dB. The FFT output is fft-shifted so
  index *i* is frequency `center − f/2 + i·f/N`. The M bin centres that fall inside `[start, stop]` (§3b step 7) are
  combined by the detector into the P points of the frame, `P = min(sweep.points, M)` (§3, the trace settings). In zero span
  the frame is the sweep's envelope at the center instead: `x` = `Grid{0, sweep_time, P}` in `s` (§3b step 7).

**`rf.mimo`: both RX channels as one stream.** On the Lime with two RX channels (§4), `rf.mimo` runs the RX stream on
channels {0, 1} at once: every frame carries both channels — the `iq` stream `rx[1]` and `rx[2]`, the `trace` stream
`trace[1]` and `trace[2]` — one FFT per channel on the same grid and window, with the same averaging settings and the
hold and average state per channel. The LO, the rate and the bandwidth are shared: one derivation writes them to both
channels and reads them back from the first. `gain`, `gain.<element>`, `antenna`, the DC/IQ corrections and
`calibrate_rx` are written to both channels and read back from both; when the two read-backs differ, the result is
`coerced` and carries the first channel's value. `channel` is ignored while it is on: a write is `rejected` with the
reason. A write of `gain`, `gain.<element>`, `antenna`, `agc.mode`, `rf.gfir`, `rf.dc_offset_mode`, `rf.dc_offset.*` or
`rf.iq_balance.*` made before the toggle is written again to both channels when `rf.mimo` is switched on, in the order
last written; a setting never written stays each channel's own, and `calibrate_rx` drops the remembered manual
corrections. A setting that does not take is named in the `rf.mimo` result's message. The wide window sweeps in steps as well: each step writes its LO to both channels and reads both (§3b step 8).
Toggling it rebuilds the stream the way a `channel` write does (§2c step 4) and sets `schema_changed`. The two RX channels
share one LO synthesizer: a `setFrequency` on either channel moves both, and both read it back (LimeSDR-USB, 2026-12-22).

**A failed stream rebuild** (a `channel` or `rf.mimo` write) fails the write and rebuilds the previous channel set, so the
values and the schema describe what runs. When that fails too, the error says so, the previous values are reported and
the next `acquire` sets the stream up.

**Overload.** A block whose |I| or |Q| reaches 0.99 of full scale in the converted float buffer clips the ADC: the
`iq` and `trace` frames made from that block, and — when any block of a zero-span sweep or of a stepped sweep clipped —
that sweep's frame, carry `overload` (device model §6; the web UI's OVLD badge, webui.md). The check runs on the buffer
the frames are made from, so it covers both wire formats: `CF32` is normalised to 1.0, and the `CS16` path divides by
the module's full scale 2048 before the same 0.99 threshold (§6d). The `trace` stream's levels are dBFS, uncalibrated to the
input, so the layer-2 input warning (device model §5) does not act on them; `max_input_level` (§4) is information.

`acquire(sink)` repeats: read one block of `N` complex samples with `read_stream` (timeout 50 ms, so a stop is seen within
~50 ms); deliver the `iq` frame; when the stream time has moved on by at least 1/30 s since the last trace frame, window, FFT
and deliver the `trace` frame. **The trace stream runs at most 30 frames per second of stream time** (`trace_min_interval_s`):
a fast `iq` rate would otherwise deliver thousands of FFTs per second that no consumer reads; the `iq` frames stay complete.
`read_stream` into the buffers the plugin reuses across frames — one per stream channel, two when `rf.mimo` is on (§3);
the frame carries its own copy (the runner keeps frames as `shared_ptr`). The window's coefficients and their coherent gain are computed when the FFT size or the window changes, never
per block, and the provenance is built once per settings sequence.

**Wide windows are swept in steps.** A window wider than one capture (§3b step 8) is swept in LO steps and stitched
into one trace frame. The plugin walks the window low to high in sub-windows one capture holds at the step rate; for each
step it writes the LO, drops the stale samples (§3), reads one block, FFTs and crops it to the sub-window and places the bins
into the frame. One trace frame per full sweep carries the stitched bins on `Grid{start, stop, P}` (§3b step 7). The `iq` stream delivers
**no frames** while the window needs more than one step: the LO jumps between steps, so the blocks stop forming one
continuous run. After each step the plugin reports the sweep's progress (`report(fraction, "sweep")`, the fraction rising to
1); the stop is checked between steps and within each step's read, so close, pause and idle are seen as in the continuous
case. A write or a stop drops a partial sweep — its bins are not delivered — and the next acquire starts the sweep again.

**The trace settings.** The trace pipeline runs in the plugin on the trace stream only — window → FFT → crop →
detector → trace mode — and never touches the `iq` stream. All four settings are `shapes_data` (§4).

- **`sweep.points`** (integer, 101 to `max_trace_points` = 32768, default 1001) is the frame's point count: the window's M
  bins are combined into `P = min(sweep.points, M)` points by the detector. A write above the window's bin count is
  `coerced` to the bin count (one bin per point) and reads back as a number; the parameter reads back the point count the
  frame holds.
- **`detector`** says how the bins of one point combine: `peak` (the group's maximum, the default), `neg_peak` (its
  minimum), `sample` (the group's middle bin — the bin nearest the point's centre) and `rms` (the power mean of its bins).
  The M bins are split into P groups as evenly as possible by index.
- **`trace[1].mode`** says what the trace does over the frames: `clear_write` (the default), `max_hold` and `min_hold` (the
  running per-point maximum and minimum over the frames) and `average` — the mean of the power of the last
  `trace[1].average_count` frames (integer, 1–1000, default 10): a running window of N once N frames are in, the first
  frames averaging what is there. The averaging domain is power — the frame's dBFS to linear power, the mean, back to dBFS
  — a fixed fact of the mode; the schema has no `average_domain` parameter.
- Hold and average act on whole frames — on the stitched frame of a stepped sweep (§3b step 8) — and restart when the
  settings sequence changes (a `shapes_data` write) or when the mode is written. The trace rate cap (30 frames/s of stream
  time) and the stepped sweep are unchanged.

**Stale samples.** After a write that runs the derivation or moves the receive chain (gain, antenna, the corrections, the
oversampling and GFIR rows), and after each step's `setFrequency`, the plugin reads the stream time and drops every block
that starts before it plus `settle_ns` = 1 ms (§3b step 8). A driver that reports no stream time drops nothing.

**Gaps.** Three signs, each setting `gap` on the **next** frame and moving the `iq` stream's `x` by the time actually lost:

- `read_stream` returning `SOAPY_SDR_OVERFLOW` (−4), a driver that reports it (`readStreamStatus` does; SoapyLMS7's
  `readStream` never does).
- a jump of the `time_ns` the `readStream` returns: the block starts later than the previous one ended by more than half a
  sample. SoapyLMS7's RX FIFO drops its oldest packets silently when the reader is slow (`fifo.h push_packet`), and the
  timestamp is the only sign of it (Settings.cpp `getSampleRate` returns the chip's real rate, so the loss is invisible in
  the rate alone).
- for a driver that returns no `time_ns` (the plutosdr): the delivered stream time falls more than 0.25 s further behind the
  host's clock than it was (its buffers hold back 4 × 1/60 s). The account starts afresh every 60 s, for the clocks drift, so
  a loss below about 0.4 % is not seen; the `gap` says that samples were lost since the last one, not where.

Other negative codes: `SOAPY_SDR_TIMEOUT` (−1) is not an error (retry); `SOAPY_SDR_STREAM_ERROR`, `CORRUPTION`,
`NOT_SUPPORTED` map to `device::Error` (`io_error`/`device_error`/`unsupported`). A stream that delivers no sample for
2 s ends `acquire` with `timeout`. A stepped sweep's step reads on until its FFT block is whole: a driver may return the
block in pieces.

**Stale samples after a write.** A write that changes what the receiver measures without restarting the stream — a
frequency, gain or antenna write, and the receive-chain writes (`rf.gfir`, `rf.dc_offset_mode`, `rf.dc_offset.*`,
`rf.iq_balance.*`, `rf.iq_tracking`, `agc.mode`, `rf.freq_correction`) — takes the stream time right after it
(`stream_time_ns`: `getHardwareTime`, the clock that stamps the blocks; 0 on a device without one); the blocks the driver still holds are older and carry the settings before the write, so they are read
and dropped, not delivered. A sample-rate or oversampling write needs none of this: SoapyLMS7 deactivates and
re-activates its own streams in `setSampleRate` (Settings.cpp:436-460), and its `OVERSAMPLING` setting re-applies the
rate the same way (Settings.cpp:942-949); SoapyPlutoSDR resizes its own buffer the same way.

**Stop.** `close` returns `Error{Code::cancelled}` at once. `pause` returns `{}` without aborting the stream (device model
§4.5); the next `acquire` resumes it. `idle` (nobody watches any more) deactivates the stream and returns `{}` — the plugin
stops what it started for acquisition (§4.5) — and the next `acquire` re-activates it. A write that rebuilds the stream while
it is idle sets it up again but does not activate it: idle stays idle. The stream is closed at close and by a rebuild (a `channel` or `rf.mimo` write).

**Settings sequence.** A write that changes any `shapes_data` parameter (the `shapes_data` column of §4 — the window
entries, `rbw`, the trace settings, `sweep_time`, the gain and its elements, `antenna`, `channel`, `trace.window`, the
derived `rf.frequency` and `trace.fft_size`, and the receive-chain rows) increments it once per write; the `iq`
stream restarts (`x` at 0), the trace buffers are re-sized when `trace.fft_size` changes, and a held or averaged trace
restarts (§3, the trace settings).

### 3a. Commands per open, per write, per frame and per poll

| | Per open | Per write | Per frame (`acquire`) | Per poll (`acquire`, §4.3) |
| --- | --- | --- | --- | --- |
| Calls | identity, channels, the ranges and lists (§2c steps 1–3); the sensor lists and their info; the libiio attribute probes of §6f; the corrections, the clocking and the settings the schema carries (`getDCOffsetMode`, `getDCOffset`, `getIQBalance`, `getClockSource`, `getReferenceClockRate`, `getMasterClockRate`, `readSetting(OVERSAMPLING)`, `readSetting(ENABLE_GFIR_LPF)`, `readSetting(CALIBRATE)` (decides the `calibrate_rx` action), `getGainMode` or the libiio `gain_control_mode`, the libiio `xo_correction` and `rssi`); the current frequency, replacing one outside its range with 100 MHz, and the host-side placement of the default window (§2c step 4); the read-back of every setting (§2c step 5: gain, the gain elements, the rate, the bandwidth, the antenna, and the values read above). Open writes nothing (§2c). | one Set per entry that needs a device call: a `sweep.*`, `rbw`, `rf.sample_rate`, `rf.bandwidth` or either `.auto` write runs the derivation of §3b once — `setFrequency`, `setSampleRate`, `setBandwidth` — and reads the three back (`getFrequency`, `getSampleRate`, `getBandwidth`); `rf.oversampling` and `rf.gfir` are applied after that derivation in the same write (the ratio and the LPF follow the rate): `write_device_setting(OVERSAMPLING)` — the module re-applies the rate with the new ratio — and `write_setting(RX, ch, ENABLE_GFIR_LPF, rf.bandwidth)` or `DISABLE_GFIR_LPF` (with `rf.mimo` on, on both channels), each read back; `gain`, `gain.<element>` and `antenna` write one Set and read it back each — with `rf.mimo` on, to both channels and read back from both, as the Lime's DC/IQ corrections are (§4); `rf.dc_offset_mode`, `rf.dc_offset.re/.im`, `rf.iq_balance.re/.im`, `rf.iq_tracking`, `agc.mode`, `rf.freq_correction` write their device call (SoapySDR or libiio, §4) and read the value back; `clock.source` and `clock.reference_rate` write one Set and read it back; one `getHardwareTime` when a derivation-triggering, gain, antenna or receive-chain write applied (the derivation moves the LO), to date the stale samples (§3); `channel`, `trace.window`, `sweep.points`, `detector`, `trace[1].mode` and `trace[1].average_count` are plugin-side (no device call); a stream rebuild (`deactivateStream`, `setupStream`, `activateStream`) only when the channel or `rf.mimo` changed and applied; the read-only results (`rf.frequency`, `trace.fft_size`, `clock.master_rate`, `rf.rssi`, `max_input_level`, the sensors, `info.*`) are never written | the first `acquire` after open — and each re-activation after `idle` — also writes the rate and the bandwidth the window holds (the derived ones, or the fixed ones when an auto is off, §3b step 4); the first one also sets up and activates the stream (§2c); then one `readStream` (50 ms timeout, retried on `SOAPY_SDR_TIMEOUT`) per block; the window, FFT and the frames are computed in the plugin, no device call, and the trace frame only every 1/30 s of stream time; on `StopReason::idle` one `deactivateStream`. A wide window (§3b step 8) trades the per-frame reads for per-step ones: each step writes its LO to every channel of the stream (`setFrequency`), drops the stale samples and reads one block per channel, and the whole sweep delivers one trace frame | at most one read of every sensor per second of host clock (`sensor_poll_interval_s`, §4): `readSensor` per global and per channel sensor; the values that differ from the plugin's cache go to `Sink::changed` (device model §4.3) — no settings sequence rises (the sensors are not `shapes_data`) |
| Audit | Every read answers a value the schema carries and the device holds; the libiio probes decide which parameters exist (§6f), so no parameter is offered that the device cannot answer. | The read-back Gets confirm what the device applied (device model §4.2); the stream is not rebuilt on a sample-rate write because SoapyLMS7 restarts its own streams in `setSampleRate`. The libiio writes are the device's own attributes — the read-back is the attribute itself. | Every call is needed: one read per block is the stream's own pace, and the FFT is host-side; in a stepped sweep each `setFrequency` moves the LO to the next sub-window, so it is needed too. | The sensors are the device's live status; the poll is the rate §4.3 leaves to the plugin, one second — fast enough to see a lock flag drop, slow enough that the SPI reads of the LMS7002M do not load the runner thread. |

### 3b. The sweep window: LO placement and derivation

The plugin turns the SDR into an analyzer (the consistency rule of device model §5): `sweep.start`, `sweep.stop`,
`sweep.center`, `sweep.span` and `rbw` (§4) are the settings a user writes; `rf.frequency` and `trace.fft_size` are
read-only results of them, and `rf.sample_rate` and `rf.bandwidth` are results while their autos are on and settings
when they are off (step 4 below). A window wider than one capture is swept in LO steps and stitched into one trace frame
(step 8). One derivation runs per write of any `sweep.*`, `rbw`, `rf.sample_rate`, `rf.bandwidth`, `rf.sample_rate.auto`
or `rf.bandwidth.auto` entry, after all entries of the write are applied, and at open host-side only (§2c step 4: the
open places the default window around the LO it reads and writes nothing):

1. **Coupling and collapse.** The window entries act in request order on the plugin's (center, span), as on the FSH
   (fsh.md §2c): `start` keeps the stop, `stop` keeps the start, `center` keeps the span, `span` keeps the center. A written
   `start`, `stop` or `center` outside the device's frequency range is `coerced` to the nearest limit (device model §4.2). An entry
   that would leave the start above the stop is `coerced`, not rejected: the written edge wins and the other edge moves to it
   — the plugin's smallest span is 0, so the window collapses onto the written edge — and every window entry of that write is
   `coerced` with the window the plugin holds; a later edge entry that lands as written ends the collapse. A `sweep.span`
   below 0 is `rejected` (there is no edge to keep) and rejects every window entry of the write, sending nothing.
2. **The guard and the usable band of one capture.** The guard keeps the DC spike of the LO leakage and the window skirt
   around it out of the displayed window: `guard = lo_guard_hz + lo_guard_bins · rbw / ENBW`, with `lo_guard_bins` = 8 — at
   least twice the widest main-lobe half-width of the supported windows (Blackman-Harris, 4 bins), with the power-of-two
   rounding of the FFT size between — and `lo_guard_hz` = 150 kHz as the fixed part. The measurement (LimeSDR-USB
   9070602503135, 2026-12-12, rectangle window, the mean power spectrum of 400 iq blocks, quiet bands at 200 MHz and
   433 MHz): the DC spike's skirt stays above the noise floor out to about 100 kHz from the LO at RBW 10 kHz and about
   90 kHz at RBW 100 kHz, so the fixed part keeps the skirt out at both RBWs and the bins part keeps the window's own main
   lobe out. The usable band of a capture is `usable_band_fraction` = 0.8 of the sample rate, below the anti-alias roll-off,
   and the whole window lies inside it on the LO's side: `span + guard ≤ 0.8 · rate / 2`. A window wider than one capture
   (`rate_max · 0.8 / 2 − guard`, `rate_max` the device's highest sample rate) does not fit one capture and is swept in LO
   steps (step 8).
3. **The LO sits outside the window**: `lo = start − guard` when that is inside the device's frequency range, else
   `lo = stop + guard`; when neither side is inside the range, the window entries are `rejected` with the reason and nothing
   is sent. The IQ images of in-window signals land on the other side of the LO, outside the window.
4. **The sample rate and the bandwidth.** `f_min = max(2 · (span + guard) / 0.8, 256 · rbw / ENBW)`: the window fits the
   usable band and the smallest FFT (step 5) still resolves the RBW; on the plutosdr the RBW term stops at the 8 MS/s its
   link sustains (step 8), so a wider RBW is coerced there. The rate is the smallest achievable rate at or
   above `f_target = min(f_min, rate_max)` (the RBW term can exceed the device's highest rate) — the smallest of
   `max(range.min, f_target)` over the device's `getSampleRateRange` entries with `range.max ≥ f_target`, so a rate inside a range gap moves to the next range above it. The
   bandwidth follows the rate: the smallest achievable bandwidth at or above the rate — for a discrete `getBandwidthRange`
   list (the plutosdr module, §6b) the next list value above it, for a continuous range the rate clamped into it — and the
   list's or range's highest value when the rate is above all of it. A filter the device cannot tune is tried once more
   1.2 times as wide. A device that reports no bandwidth range gets no
   `setBandwidth` and the plugin's copy carries the rate.

   **A fixed rate or bandwidth.** With `rf.sample_rate.auto` off, the rate is the fixed `rf.sample_rate` — the
   derivation writes it instead of deriving one, and the window must fit the capture's usable band:
   `span + guard ≤ 0.8 · rate / 2`. A window that does not fit is `coerced`, not rejected: the span shrinks to
   `0.4 · rate − guard` — the widest span the usable band holds at that rate — around the same center, and every window
   entry of that write reads back `coerced` with the window the plugin holds. A fixed rate also ends the stepped sweep of step 8 — the window is one capture, never
   stepped — because the step rate is the device's throughput limit, not a measurement the fixed rate describes. A rate
   write outside the device's `getSampleRateRange` is coerced to the nearest limit (device model §4.2); the plutosdr's
   sustained rate stays below 8 MS/s whatever the rate (§6 "Bench measurements"), so a fixed rate above it corrupts the stream
   like a derived one does — the user's choice, stated here. With `rf.bandwidth.auto` off, the derivation writes the
   fixed `rf.bandwidth` instead of the rate-following one; the fixed bandwidth does not constrain the window or the
   rate — it is the receive filter the user picks (alias suppression against span), and a write outside the device's
   overall bandwidth bounds is coerced to the nearest limit, the device's own rounding reading back as a coercion. A
   write of `rf.sample_rate` or `rf.bandwidth` while its auto is on turns the auto off and applies the value (the front
   panel's manual override, device model §5); turning an auto off freezes the rate or bandwidth at the value it reads.
   The fixed rate is written whatever the span: zero span (span 0) fits any rate and runs on it unchanged (§3b step 7),
   and a channel write re-applies it on the new channel, coerced into that channel's `getSampleRateRange` (§4, the
   `channel` rule). The defaults keep both autos on: today's behaviour.
5. **The FFT size follows the RBW.** `N` is the power of two closest to `ENBW · rate / rbw` on a log scale, clamped to the
   existing 256–16384 limits (`trace.fft_size`); the resolved RBW is `ENBW · rate / N`, read back as a number, never "auto",
   and an `rbw` write whose resolved value differs from the request is `coerced` with it. ENBW per window: rectangle 1.0,
   hann 1.5, blackman_harris 2.0. An `rbw` write re-derives the whole way: the guard follows the RBW, so the LO and the rate
   may move with it while the window stays on screen.
6. **The write.** The derivation writes `setFrequency(lo)`, `setSampleRate(rate)`, `setBandwidth(bw)` and reads all three
   back; the frequency it moved stamps the stale samples (§3). A failed Set rejects the window entries with the device's
   message and re-reads the settings, so a read shows what the device holds. The settings sequence rises once per write that
   changed a `shapes_data` value (§6.1 of the device model); `ref_level` and `display.range` are not `shapes_data` — a write
   of them moves the plot's axis without restarting the stream.
7. **The frames.** The trace FFT is cropped to the window: the `M` bin centres inside `[start, stop]` are combined by the
   detector into the frame's `P = min(sweep.points, M)` points (§3, the trace settings), so the frame's `x` is
   `Grid{start, stop, P}` — the axis is exactly the window the write asked for. The bin centres do not in general sit
   exactly on that grid — the bin width does not divide the span — so a grid position carries its bin to within one bin. A
   window that holds no bin centre — one narrower than a bin — delivers the single bin centre nearest `start` as
   `Grid{start, stop, 1}`. **Zero span (`sweep.span` 0)** is the level at the center against time (device model §6):
   the derivation keeps its LO `guard` below the center, every full block contributes the level of the crop's single bin
   at the center, and after `sweep_time · rate / N` blocks (rounded, at least one) one trace frame goes out — the envelope
   decimated to `P = min(sweep.points, blocks)` points by the detector, `x` = `Grid{0, sweep_time, P}` in `s`. The `iq`
   stream delivers no frames in zero span, as in a stepped sweep (step 8); a partial block cannot be transformed and only
   moves the stream time on. The `iq` stream keeps the LO-centred samples unchanged and says its center through
   `rf.frequency` in the provenance (§3).
8. **Wide windows are swept in steps.** A window wider than one capture at the device's highest rate —
   `span > rate_max · 0.8 / 2 − guard` — is swept in LO steps and stitched into one trace frame (§3); with a fixed
   sample rate (step 4) the window is one capture and is never stepped. The **step rate** is
   the device's highest sample rate; the `plutosdr` driver steps at `plutosdr_step_rate_hz` = 8 MS/s instead, and the LimeSDR's
   two channels (`rf.mimo`) take 30.72 MS/s as their highest derived rate, stepped or not (§5). The choice
   comes from the retune-settling measurement of 2026-12-12 (the first block after a `setFrequency` against the steady one,
   their mean absolute difference, plus a 0–20 ms delay sweep): the LimeSDR's difference at its highest rate
   61.44 MS/s is 0.003–0.014, flat across the delays, so it steps there; the samples captured up to 0.3 ms after the stream
   time read behind `setFrequency` still carry the retune in about one step in 100 (a noise floor up to 10 dB high, terminated
   input, 2026-12-22), so every write and every step drops `settle_ns` = 1 ms beyond that time; the
   LibreSDR's difference is ~0.36 at 61.44 MS/s and flat across the delays — not a transient but the driver buffer
   overflowing, because its data link sustains only 8 MS/s (§6) — against ~0.0012 at 8 MS/s, so it steps at the sustained
   rate. On the bench the lime's 70–1000 MHz sweep at RBW 100 kHz runs 51 steps and the LibreSDR's 400–500 MHz sweep runs
   45 steps in 0.10 s (2026-12-12). One step's sub-window is the widest one capture holds at the step rate with the LO
   outside the **near-LO strip**: the lime's measured noise floor within a few MHz of the LO is biased, and the bias moves
   with the LO, so a step whose LO sits only `guard` below its sub-window prints a floor step at the seam (measured
   2026-12-12: the 70–1000 MHz sweep's seam steps of ~4–10 dB on the probe and up to 10–15 dB in the webui screenshot sit
   exactly on the sub-window seams, move when the grid moves, and vanish in a single capture). Each step's LO therefore sits
   at least `near_lo_strip_hz` = 6 MHz below its sub-window when the step rate holds the strip — `0.8 · step_rate / 2 >
   6 MHz` — else the ordinary guard of step 3: `lo_dist = max(guard, 6 MHz)` when the strip fits, else `guard`, and
   `sub_width = 0.8 · step_rate / 2 − lo_dist`. The window is cut into the fewest equal sub-windows of at most that width,
   low to high, so `n = ceil(span / sub_width)` steps, and every step places its LO `sub_start − lo_dist`, else
   `sub_stop + lo_dist` when that is outside the device's frequency range — so no step's DC spike, images or near-LO biased
   floor land in its sub-window. The plutosdr's 8 MS/s step rate gives `0.8 · 8 MHz / 2 = 3.2 MHz < 6 MHz`, so it keeps the
   ordinary guard. Every step uses the same rate, bandwidth and FFT size, so every bin is equally wide.
   Per step the plugin writes `setFrequency(lo)` to every channel of the stream, drops the stale samples as §3 does after
   a frequency write per channel, reads one block per channel, windows, FFTs, crops each to the sub-window and places its bins into
   the frame — with `rf.mimo` on the stitched frame carries both channels (§3). The frame is one trace frame per
   full sweep, `x` = `Grid{start, stop, P}` as in step 7, unit dBFS. Its total points are capped by `max_trace_points` =
   32768: an `rbw` that would give more is `coerced` up to the smallest RBW that fits, read back as a number. The `iq`
   stream delivers no frames while the window is stepped (§3); `rf.frequency` reads back the first step's LO, and
   `rf.sample_rate`, `rf.bandwidth` and `trace.fft_size` stay the read-only results of the window.

   **A plutosdr step reads old samples.** The module sets no stream time and its receive buffers hold samples from before
   the retune. For a stepped window the stream is set up with `bufflen` = the power of two at or above `rate / 500` (at
   least 4096; 2 ms), and every step drops `plutosdr_stale_buffers` = 5 buffers after its retune. The module resets the
   buffer length on every rate write, so the next start of a stream whose rate was written sets it up anew.

## 4. Schema

Ranges "from the device" are read at open (`getSampleRateRange`, `getBandwidthRange`, `getFrequencyRange`, `getGainRange`,
`listGains`, `listAntennas`) and are the plugin's `ranges`; a write outside a range is `coerced` to the nearest limit and the
result carries the value applied (device model §4.2), while a value of a wrong type is rejected. The plugin receives on the
RX direction only. A rejected entry carries the value the device holds, and a `run` of an unknown action is
`invalid_argument`. The `plutosdr` driver carries the same ids, labels,
units and tags; its ranges and lists are the device's own, read the same way (§6b).

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Driver |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `sweep.start`, `sweep.stop` | real, Hz | the device's frequency range (`getFrequencyRange(RX)`) | rw | yes | `spectrum.start`, `spectrum.stop` | plugin copy / the window rule of §3b step 1 | both |
| `sweep.center`, `sweep.span` | real, Hz | center: the device's frequency range; span: no range, smallest span 0; a window wider than one capture is swept in steps (§3b step 8) | rw | yes | `spectrum.center`, `spectrum.span` | plugin copy / the window rule of §3b step 1 | both |
| `sweep.points` | integer | 101 to `max_trace_points` (32768), default 1001, coerced to the nearest limit outside the range (device model §4.2); above the window's bin count it is coerced to the bin count (§3) | rw | yes | `spectrum.points` | plugin copy / the detector combines the window's bins into it (§3) | both |
| `rbw` | real, Hz | no range; resolved to the FFT ladder (§3b step 5), capped by `max_trace_points` (§3b step 8) | rw | yes | `spectrum.rbw` | the resolved value / sets the FFT size (§3b) | both |
| `detector` | choice | `peak`, `neg_peak`, `sample`, `rms` (tag_values the same), default `peak` | rw | yes | `spectrum.detector` | plugin copy / plugin copy (§3) | both |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `min_hold`, `average` (tag_values the same), default `clear_write` | rw | yes | `spectrum.trace_mode` | plugin copy / plugin copy; a write restarts the hold and average (§3) | both |
| `trace[1].average_count` | integer | 1–1000, default 10 | rw | yes | `spectrum.average_count` | plugin copy / plugin copy (§3) | both |
| `sweep_time` | real, s | 0.01–600, default 0.1, coerced to the nearest limit outside the range (device model §4.2); shapes the zero-span frame only (§3b step 7) | rw | yes | `spectrum.sweep_time` | plugin copy / plugin copy | both |
| `ref_level` | real, dBFS | no range; default 0 | rw | no | `spectrum.ref_level` | plugin copy / plugin copy | both |
| `display.range` | real, dB | no range; default 100 | rw | no | `spectrum.display_range` | plugin copy / plugin copy | both |
| `rf.frequency` | real, Hz | `getFrequencyRange(RX)` | r | yes | `iq.center` | `getFrequency` / — (the derived LO, §3b; the first step's LO when the window is stepped, §3b step 8) | both |
| `rf.sample_rate` | real, Hz | `getSampleRateRange(RX)` | rw | yes | `iq.sample_rate` | `getSampleRate` / `setSampleRate` while `rf.sample_rate.auto` is off; the derived rate while it is on (§3b step 4) | both |
| `rf.sample_rate.auto` | boolean | | rw | no | | plugin copy / plugin copy; on (the default): the derivation picks the rate; a `rf.sample_rate` write turns it off (§3b step 4) | both |
| `rf.bandwidth` | real, Hz | `getBandwidthRange(RX)` (the plutosdr's discrete list, one range per value) | rw | yes | | `getBandwidth` / `setBandwidth` while `rf.bandwidth.auto` is off; the rate-following value while it is on (§3b step 4) | both |
| `rf.bandwidth.auto` | boolean | | rw | no | | plugin copy / plugin copy | both |
| `rf.mimo` | boolean | | rw | yes | | plugin copy / the toggle rebuilds the stream on both channels or back to the one (§3, the rule below) | Lime only |
| `rf.oversampling` | integer | allowed 0 (auto), 1, 2, 4, 8, 16, 32 | rw | yes | | `read_device_setting(OVERSAMPLING)` / `write_device_setting(OVERSAMPLING)`; the module re-applies the rate with the new ratio on channel 0 only (SoapyLMS7/Settings.cpp:942-949), so on another channel the new ratio shows in the next derivation's read-back; a ratio the chip cannot run is `rejected` and the previous one written back (the module would keep it and fail every later rate write) | Lime only |
| `rf.gfir` | boolean | | rw | yes | | `read_setting(RX, ch, ENABLE_GFIR_LPF)` (≥ 0 is on) / `write_setting(RX, ch, ENABLE_GFIR_LPF, rf.bandwidth)` or `DISABLE_GFIR_LPF`, on every channel of the stream; while it is on, every rate or bandwidth the derivation writes is followed by the passband with the new bandwidth | Lime only |
| `rf.dc_offset_mode` | boolean | | rw | yes | | Lime `getDCOffsetMode`/`setDCOffsetMode`; the LibreSDR would use the libiio `bb_dc_offset_tracking_en` + `rf_dc_offset_tracking_en`, but the bench (2026-12-14) found the firmware does not carry them, so the row is absent on it (§7) | both (absent on the bench LibreSDR) |
| `rf.dc_offset.re`, `rf.dc_offset.im` | real | | rw | yes | | `getDCOffset`/`setDCOffset` — the complex I/Q of LimeSuite, the chip's correction units | Lime only |
| `rf.iq_balance.re`, `rf.iq_balance.im` | real | | rw | yes | | `getIQBalance`/`setIQBalance` — the complex gain·polar(1, phase) of SoapyLMS7/Settings.cpp:237-258 | Lime only |
| `rf.iq_tracking` | boolean | | rw | yes | | libiio `quadrature_tracking_en` (§6f); the bench (2026-12-14) found the LibreSDR's firmware does not carry it, so no bench device offers the row (§7) | absent on the bench |
| `agc.mode` | choice | `manual`, `slow_attack`; over `ip:` also `fast_attack`, `hybrid` (the AD9361 driver's enum values — the bench (2026-12-14) confirmed all four write and read back, §7) | rw | yes | | over `usb:` the module's `setGainMode`/`getGainMode` — the module writes `gain_control_mode` `manual`/`slow_attack` through its own context (PlutoSDR_Settings.cpp:391-412) and `getGainMode` answers its cached bool; over `ip:` the plugin's libiio context writes and reads the `gain_control_mode` channel attribute (§6f) | LibreSDR only |
| `clock.source` | choice | the device's `listClockSources` (`internal`, `external`) | rw | no | | `getClockSource`/`setClockSource` | Lime only |
| `clock.reference_rate` | real, Hz | | rw | no | | `getReferenceClockRate`/`setReferenceClockRate` (the device clamps a negative rate to 0 and reads 0 while the source is `internal`) | Lime only |
| `clock.master_rate` | real, Hz | | r | no | | `getMasterClockRate` | Lime only |
| `rf.freq_correction` | real | | rw | yes | | libiio `xo_correction` (§6f); written to the driver at run time only, nothing is stored in the device's flash or EEPROM; the bench (2026-12-14) found the unit is not ppm — the attribute reads 40000000 and refuses writes outside a narrow window around it (§7) | LibreSDR over `ip:` |
| `rf.rssi` | real | | r | no | | libiio `rssi` of `ad9361-phy` `voltage0` (§6f); the unit is the device's own | LibreSDR over `ip:` |
| `status.temperature` | real, °C | | r | no | | the sensor `lms7_temp` (Lime) / `ad9361-phy_temp0` (LibreSDR) | both |
| `status.board_temperature` | real, °C | | r | no | | the sensor `xadc_temp0` | LibreSDR |
| `status.clock_locked`, `status.lo_locked` | boolean | | r | no | | the sensors `clock_locked` / `lo_locked` (the channel sensor of the current RX channel) | Lime only |
| `status.receiver_fault` | text | | r | no | | set while the receiver has repeated one value for 65536 samples (an AD9361 outside `fdd`, §6f), with a warning in the log; empty otherwise | LibreSDR |
| `status.xadc_voltage0` … `status.xadc_voltage8` | real, V | | r | no | | the xadc supply sensors (`vccint`, `vccaux`, `vccbram`, `vccpint`, `vccpaux`, `vccoddr`, `vrefp`, `vrefn` and the ninth the module lists) | LibreSDR |
| `status.adm1177_current0`, `status.adm1177_voltage0` | real, A / V | | r | no | | the adm1177 sensors | LibreSDR |
| `status.ad9361_phy_voltage2` | real, V | | r | no | | the AD9361's own voltage sensor the module lists | LibreSDR |
| `info.hw_serial`, `info.fw_version` | text | | r | no | | the `hardware_info` keys the module's `getHardwareInfo` carries from the libiio context (PlutoSDR_Settings.cpp:102-107) | LibreSDR |
| `gain` | real, dB | `getGainRange(RX)` (overall) | rw | yes | | `getGain` / `setGain` (overall; both channels with `rf.mimo` on, the rule below) | both |
| `gain.<element>` | real, dB | `getGainRange(RX, element)`, one per `listGains(RX)` | rw | yes | | `getGain(element)` / `setGain(element)`; both channels with `rf.mimo` on | both |
| `antenna` | choice | `listAntennas(RX)` | rw | yes | | `getAntenna` / `setAntenna`; both channels with `rf.mimo` on | both |
| `channel` | integer | 0 to `numChannels(RX)−1`, default 0 | rw | yes | | the channel in use / re-setup on it; `rejected` while `rf.mimo` is on (the rule below) | both |
| `trace.fft_size` | integer | powers of two 256–16384 | r | yes | | plugin copy / — (derived from the RBW, §3b step 5) | both |
| `trace.window` | choice | `rectangle`, `hann`, `blackman_harris`, default `rectangle` | rw | yes | | plugin copy / plugin copy | both |
| `max_input_level` | real, dBm | 10 for the `lime` driver, 2.5 for `plutosdr`; absent for any other driver | r | no | `device.max_input_level` | the driver the device was opened with: the LimeSDR-USB's "Max. Safe Rx Input Power: 10 dBm (absolute maximum)" (MyriadRF LimeSDR-USB docs); the AD9361 data sheet Rev. D, Absolute Maximum Ratings, "RF Inputs (Peak Power) 2.5 dBm" (the AD9363 shares the RX front end) | both |
| `info.driver`, `info.hardware`, `info.serial`, `info.name` | text | | r | no | | `getDriverKey`, `getHardwareKey`, `hardware_info` at open | both |
| stream `iq` | iq; channel `rx[1]` — `rx[1]`, `rx[2]` with `rf.mimo` on — complex vs s | | | | | `read_stream` | both |
| stream `trace` | trace; channel `trace[1]` — `trace[1]`, `trace[2]` with `rf.mimo` on — dBFS vs Hz | | | | | FFT of `read_stream` | both |
| action `calibrate_rx` | label "Calibrate RX", no arguments, not cancellable | | | | | `write_setting(RX, ch, CALIBRATE_RX, bw)` on every channel of the stream, `bw` the current `rf.bandwidth` clamped to 2.5–120 MHz (§2b) | Lime only |

Rules of the rows:

- **Analyzer tags on the window.** `sweep.*`, `rbw`, `ref_level` and `display.range` carry the analyzers' tags
  (device model §5, the consistency rule) and the labels the FSH and the tinySA plugins use — `Start`, `Stop`,
  `Center`, `Span`, `RBW`, `Reference level`, `Display range` (`plugins/fsh/src/schema.cpp:267–344`,
  `plugins/tinysa/src/schema.cpp:120–199`) — so
  the web UI groups them onto Frequency, Bandwidth and Amplitude by tag with no device-specific code. `rf.*`, `gain*`,
  `antenna`, `channel` stay untagged, except `rf.frequency` (`iq.center`) and `rf.sample_rate` (`iq.sample_rate`), from
  which layer 2 computes the spectrum of the `iq` stream (device model §5 adds new tags with the functions that need
  them); `trace.fft_size` carries no tag either: it is the FFT size, not the points per trace —
  `sweep.points` carries §5's `spectrum.points`. No new tag is added to device_model.md for the window.
- **Groups.** The schema declares the groups `frequency` (`rf.frequency`), `bandwidth` (`rf.sample_rate*`,
  `rf.bandwidth*`, `rf.oversampling`, `rf.gfir`, `trace.*`), `amplitude` (`gain`, `gain.<element>`, `antenna`,
  `agc.mode`), `status` (the read-outs: `status.*`, `info.*`, `rf.rssi`, `clock.master_rate`, `max_input_level`) and
  `generator` (§4a). The web UI shows `status` in its Setup chip, after the settings.
- **Trace settings.** `sweep.points`, `detector`, `trace[1].mode` and `trace[1].average_count` carry the analyzers'
  tags and the labels the device model §5 table and the FSH use — `Points`, `Detector`, `Trace mode`, `Sweep count` — and
  are plugin-side: the detector and the trace modes run in the plugin on the trace stream (§3), with no device call. The
  web UI groups them onto Frequency and Bandwidth by tag (`spectrum.points` in Frequency; `spectrum.detector`,
  `spectrum.trace_mode` and `spectrum.average_count` in Bandwidth) with no device-specific code.
- **Per-element gain.** `gain.<element>` ids are the `listGains(RX)` element names lower-cased with characters outside
  `[a-z0-9_]` replaced by `_`; the plugin keeps the map back to the device's element name for the SoapySDR call. Two names
  that sanitize alike (`LNA W` and `LNA_W` both → `lna_w`) get `_2`, `_3` suffixes, so the schema never holds a duplicate id.
- **`channel`.** An integer RX channel index. A write to another channel deactivates and closes the current stream and sets one
  up on the new channel (§2c step 4); the stream's channel set stays `rx[1]`, so no schema change. The new channel's ranges,
  gain elements and antennas are re-read and the schema rebuilt, so a multi-channel device with per-channel differences is
  correct on the new channel; the derivation of §3b runs again, so the window the plugin holds is placed on the new channel
  too. A write is `rejected` while `rf.mimo` is on: the channel is ignored.
- **`rf.mimo`.** A boolean, offered on the Lime with two RX channels (`numChannels(RX) ≥ 2`) only — the LibreSDR reports
  one channel and carries no such row. On, the RX stream runs on channels {0, 1} as one stream and every frame carries
  both channels (§3). The LO, the rate and the bandwidth are shared: one derivation writes them to both channels and
  reads them back from the first. A write toggles it: the stream is rebuilt the way a `channel` write rebuilds it
  (§2c step 4), the schema's stream rows follow, and `schema_changed` is set. `gain`, `gain.<element>`, `antenna`, the
  DC/IQ corrections and `calibrate_rx` are written to both channels and read back from both; when the two read-backs
  differ, the result is `coerced` and carries the first channel's value. The row is `shapes_data`: a toggle rises the
  settings sequence and restarts the `iq` run.
- **Read-only.** A write to an `info.*` id, to a derived value (`rf.frequency`, `trace.fft_size`), to `clock.master_rate`,
  to `rf.rssi` or to any `status.*` sensor is `rejected` "read-only"; the schema marks them `access: read`.
- **The autos (device model §5).** `rf.sample_rate.auto` and `rf.bandwidth.auto` are booleans with `auto_of` on
  their value; on (the default) the value is the derivation's result and a write of it turns the auto off and applies
  the value (§3b step 4). Off, the value is the fixed setting: the rate constrains the window (span coerced to one
  capture, no stepped sweep), the bandwidth is the receive filter. The two flags are not `shapes_data`; the values they
  control are, and the settings sequence rises when a derivation moves them.
- **Receive-chain rows are `shapes_data`.** `rf.oversampling`, `rf.gfir`, `rf.dc_offset_mode`, `rf.dc_offset.*`,
  `rf.iq_balance.*`, `rf.iq_tracking`, `agc.mode` and `rf.freq_correction` change what the receiver measures, so the
  frames carry them as provenance and a write that changes one rises the settings sequence — as `gain` does today. The
  clocking rows (`clock.*`) and the status sensors are not `shapes_data`.
- **The sensors.** The schema carries the sensors the device lists (`list_sensors`, plus the current RX channel's
  `lo_locked` on the Lime): their ids are the mappings of the table, the rest `status.<the sensor name sanitized like
  the gain elements>`; their type and unit are the device's `sensor_info` answers (boolean or real, V, A), and the
  plugin maps the devices' temperature unit `C` to `°C` (both modules answer `C`). `read`
  refreshes them; `acquire` polls them at most once per second of host clock and reports the changed ones with
  `Sink::changed` (§3a, device model §4.3). A sensor the device does not list has no parameter.
- **libiio availability (§6f).** `rf.iq_tracking`, `rf.freq_correction`, `rf.rssi`, the `fast_attack`/`hybrid`
  choices of `agc.mode` and the LibreSDR's `rf.dc_offset_mode` need the plugin's libiio context, which exists only for
  a plutosdr address over `ip:`; over USB the parameters are absent (not faked — §6f states why). `rf.dc_offset_mode`
  is present on both drivers: the Lime's through SoapySDR.
- **The `calibrate_rx` action.** Lime only (§2b); the user starts it, the runner pauses the acquisition for it
  (device model §4.4), it is not cancellable and returns no values. The bench never runs it — "unverified on the
  bench" (§2b).
- **`rf.sample_rate` does not rebuild the stream.** SoapyLMS7 deactivates and re-activates its own streams inside
  `setSampleRate` (Settings.cpp:436-460) and SoapyPlutoSDR resizes its own buffer inside `setSampleRate`
  (PlutoSDR_Settings.cpp:571-572, under the driver's stream mutex), so the derivation of §3b only writes the rate and reads
  it back; the `iq` run restarts with the settings sequence (`x` at 0). A driver that cannot re-tune a running stream would
  need the rebuild; neither driver in the list is one.
- **`info.serial` is empty on the LimeSDR-USB**, which does not report its serial through `getHardwareInfo`; the discovery
  finds the serial by enumeration (§1), so the address and the `Found` carry it even though `info.serial` does not.
- **Settings sequence.** One increment per `write` that changed any `shapes_data` value, as read back.
- **Consciously not offered.** LimeSDR: test signals (the SoapyLMS7 channel settings `TSG_NCO` and
  `TSP_CONST`; the hardware tests write `TSG_NCO` through the `Soapy` seam, §5), chip config save/load (`SAVE_CONFIG`, `LOAD_CONFIG` — files on the
  host), register access (`writeRegister`, `readRegister` — debug), GPIO (board hardware-specific), hardware time
  (`hasHardwareTime`, `getHardwareTime` — stream timestamps for sync). LibreSDR: RX FIR decimation filters (set inside libad9361 by
  `setSampleRate`), antenna/port select (the module offers the single `A_BALANCED` choice; the AD9363's other inputs are
  unreachable through it), loopback/BIST (`loopback`, `bist_*`, unverified — self test; the TX is open, so a safe
  self-check), external clock (hardware only, not in the module), second RX channel (the module reports one channel).

## 4a. Generator

Present only when the driver reports a TX channel; it drives TX channel 0. Every setting is held by the plugin while the
output is off and written at switch-on; while it is on, a change goes to the device at once. There is no level in dBm: the
SDR has no absolute level calibration.

| Parameter | Type | Meaning |
| --- | --- | --- |
| `generator.output` | boolean, tag `generator.output` | the output; off at every open; in one `write` it is applied last, on the final rate |
| `generator.tracking` | boolean, label "Tracking" | the output follows the receiver's sweep (below); `generator.frequency`, `.offset` and `.waveform` do not apply while it is on |
| `generator.frequency` | real, Hz, tag `generator.frequency` | the carrier: the TX LO plus the offset |
| `generator.offset` | real, Hz | the carrier's baseband frequency, default 100 kHz: the TX LO's leakage then stands apart from the carrier |
| `generator.digital_level` | real, dBFS, −90…0, default −6 | the waveform's peak against full scale |
| `generator.waveform` | `cw`, `am`, `fm`, `two_tone` | |
| `generator.mod_rate` | real, Hz | the modulating sine of AM and FM |
| `generator.depth` | real, % | AM depth |
| `generator.deviation` | real, Hz | FM peak deviation |
| `generator.spacing` | real, Hz | the distance between the two tones, centred on the carrier |
| `generator.gain.<element>` | real, dB | the TX gain elements as the driver gives them; more is stronger |
| `generator.antenna` | choice | only when there is more than one TX antenna |
| `generator.bandwidth` | real, Hz | only when the driver offers TX bandwidths |
| `generator.underruns` | integer, read | times the transmitter ran out of samples |
| `generator.fault` | text, read | why the output switched itself off, or that switching it off failed |

A thread of its own writes the stream; the runner's thread joins it around every change of the stream, the rate or a TX
setting. The waveform is phase-continuous (two 32-bit phase accumulators over one sine table).

**Shared rate.** The transmitter runs at the receiver's sample rate. A waveform that reaches farther from the TX LO than
0.4 · rate is refused, at switch-on and for any later write — of a generator setting or of a receive setting that would
lower the rate — and the message says what to change. A receive rate change that fits is applied with the output on: the
thread pauses, the TX rate is written and the phase steps follow it. A rate that cannot be written switches the output off.

**Underruns** are the stream's `SOAPY_SDR_UNDERFLOW` answers plus an estimate from the host clock (SoapyPlutoSDR reports
none): a write that comes more than 10 ms after the written samples have run out counts one. Shorter gaps are not seen.

### Tracking

With `generator.tracking` on, the `trace` stream is the response between the transmitter and the receiver. The window is
swept in steps (§3b step 8), also when one capture would hold it, at a rate both directions hold: the plutosdr's 2.5 MS/s
(§2b), 10 MS/s on the LimeSDR (`lime_tracking_rate_hz`). It needs a span and the automatic sample rate.

- **One capture per step.** The output is a multi-tone on the bins the step reads, one tone per bin (Newman phases, a period
  of one FFT, peak at `generator.digital_level`), built by an inverse FFT, so a step measures all its bins at once with no
  window leakage: `trace.window` does not apply, the FFT is rectangular and the RBW is the bin width.
- **The two LOs are apart.** The TX LO stands above the RX LO (below, where the step's RX LO is above its bins) and the
  tones are sent from the other side of it, so what the TX baseband leaks into the receiver, which adds with a phase that
  changes at every retune, falls outside the bins read.
- **Order per step:** RX LO, TX LO (read back, §2b), the new waveform, then the stale samples are dropped.
- **A lost step.** A gap in the transmitter's samples leaves part of a step, or all of it, without signal and no underrun
  says so. With the output on, a step in which any group of 8 neighbouring bins (`lost_group_bins`, mean power) reads 10 dB
  or more (`lost_step_db`) below the same group in the sweep before is captured once more, past the blocks already queued;
  the second capture stands, whatever it reads. A write starts over: the first sweep after it has nothing to compare
  with.
- **Output.** The write of `generator.tracking` switches the output off; only a write of `generator.output` switches it on.
  It goes off when the sweep stops or pauses with no watcher, and on every off path of §2b. Switching it on puts the TX LO
  on the first step.
- **Level.** The received level follows the TX gain elements and `gain`; a clipped step carries `overload`. The levels are
  dBFS; the gain of a device under test is the difference to a stored through
  ([trace math](../measurement.md#trace-math)).

**Unverified on the LimeSDR:** what leaves the TX ports (frequency, level, waveform, the effect of the gain elements and
of the antenna choice) — nothing is cabled to them; §2b has what the device does on the digital side.

## 5. Tests

- Unit tests (`rfbench_ut_soapy`, suite `Soapy`) run on the fake of the `Soapy` interface (`tests/fake_soapy.hpp`) through
  `open_soapy` with the fake injected: ranges, settings and stream samples are scripted and every call (with its direction
  and, where it takes one, its channel) is logged. No SoapySDR and no hardware, except `TheSoapyModuleLoads`, which loads the built module and lets its discovery
  enumerate the drivers in the list (it only checks that enumeration does not fail). The plutosdr unit tests run on the
  fake's Pluto-like script and the driver's fake enumeration (§6e).
- Hardware tests (`rfbench_hw_soapy`, suite `SoapyHardware`, `TIMEOUT` per test; skipped unless
  `RFBENCH_HARDWARE=1`; a test whose LimeSDR is not found skips with a message naming it). They carry the label
  `hardware` (the table below). They open the real `SoapySdr` and
  run receive-only on the LimeSDR (the generator's are the suite `LimeTransmit`); every test deactivates and closes the stream on every path, also on failure, and has a time limit.
- The bench ([bench rules](../development/hardware_bench.md)): the LimeSDR is attached, receive only, with all its RX inputs terminated. No test needs a signal at an input. The `LimeTransmit` tests transmit into the open TX ports.

### Unit tests

The generator's tests (suite `Generator`, plutosdr fake) cover each off path of §2b, the switch-on order, the refusals,
the rate change with the output on, the waveforms' sidebands and levels, the underrun count, the switch-off at open and
the plutosdr's lowest rate. The suite `Tracking` (plutosdr fake) covers the rate, the output staying off until written,
the two LOs and the tones per step, a window at the band's edge, a changed span with the output on, the output going
off, the plutosdr's rate cap under a carrier, the samples a step drops and the second capture of a step that lost part
of its signal. On the lime fake they cover the LimeSDR's behaviour of §2b: the RX LO written again after the TX LO, the
RX stream inactive at every TX stream setup, the rate write after a rebuild and after `rf.oversampling`, the gain
read-back limits and the unset TX bandwidth.


- `TheSoapyModuleLoads`.
- `ASoapyBuildsTheSchemaFromTheFakeRanges` (the `rf.sample_rate`, `rf.bandwidth`, `rf.frequency`, `gain` ranges and the
  `gain.<element>`, `antenna` lists come from the fake's `getSampleRateRange`/`getBandwidthRange`/`getFrequencyRange`/
  `getGainRange`/`listGains`/`listAntennas`).
- `ASoapyOpenWritesNothingAndReadsTheDevicesValues` (§2c classification: open makes no `set_` call at all — no LO,
  no rate, no bandwidth, no gain, no antenna; the window is placed around the LO the device holds, `start = LO + guard`
  (§3b step 3); the read-back shows the device's gain, antenna, frequency, rate and bandwidth).
- `ASoapyFiveOpenCloseCyclesLeaveTheFrequencyUnwritten` (on a fake at 100 MHz, five open/close cycles leave the
  device's frequency at 100 MHz — the open writes no `setFrequency`, so open and close do not move it).
- `ASoapyCloseOfAnIdleDeviceMakesNoDeviceCall` (the open sets up no stream, so the close of an idle device makes no
  device call — the destructor has no stream to deactivate or close).
- `ASoapyReadsBackEverySetting` (write each of `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span`, `rbw`, `ref_level`,
  `display.range`, `gain`, `gain.<element>`, `antenna`, `channel`, `trace.window`; each reads back `applied` or `coerced`,
  never `rejected`; the read-only derived values `rf.frequency` and `trace.fft_size` read back what the device does, and
  `rf.sample_rate`/`rf.bandwidth` read back the device's held values — their settings side is covered by the
  receive-control tests).
- `ASoapyIqBlocksHaveTheSizeAndTimestamps` (the `iq` frame's block size — the derived FFT size — and its `x` grid in seconds
  from the stream start; the grid restarts at 0 on a settings-sequence change).
- `AStreamWithoutTimesThatFallsBehindTheClockSetsGap` (no stream time; the host's clock runs 0.2 s ahead without a `gap`, 0.5 s more
  with one, and `x` moves by the loss).
- `ASoapyOverflowSetsGapOnTheNextFrame` (a `read_stream` returning `SOAPY_SDR_OVERFLOW` marks the next frame `gap`).
- `ASoapyFramesOfAClipBlockCarryOverload` (§3: the fake's default tone at amplitude 1.0 reaches full scale, so the
  `iq` and `trace` frames made from those blocks carry `overload`).
- `ASoapyBlocksBelowTheClipThresholdStayClean` (§3: amplitude 0.5 stands below the 0.99 threshold, and no frame
  carries `overload`).
- `ASoapyTimestampJumpSetsGapAndMovesTheTime` (the fake's timestamp jumps with no error code: `gap` is set and the frame's
  time moves by the real jump).
- `ASoapyDeliversAtMostThirtyTraceFramesPerSecondOfStream` (1 s of fake stream gives 30 ± 1 trace frames while the `iq`
  frames stay complete).
- `ASoapyDropsTheStaleSamplesAfterAWrite` (the blocks older than the stream time taken after a window write — it moves the
  LO — are read and dropped, not delivered).
- `ASoapyFftOfAKnownToneFindsTheBinAndLevel` (a complex tone at a known bin inside a written window, rectangular window: the
  cropped frame's peak is at that bin and the level is within 0.1 dB of 0 dBFS).
- `ASoapyMakesNoTransmitCall` (the fake saw no call with `SOAPY_SDR_TX` over open, a write of every setting and an acquire,
  and every stream was set up with `skipCal=true`).
- `ASoapyCloseDuringAReadStreamReturnsWithin200Ms` (a `read_stream` that blocks; `close` ends it within 200 ms).
- `ASoapyCoercesWindowEdgesOutsideTheFrequencyRange` (a window edge outside the fake's frequency range is `coerced` to the
  limit and the window is derived from the clamped edges, device model §4.2).
- `ASoapyCoercesNumbersOutsideTheRanges` (a `gain`, `sweep.points`, `trace[1].average_count` and `channel` write outside the
  range is `coerced` to the nearest limit and carries the value applied).
- `ASoapyRejectsWritesToReadOnlyParameters` (a write to an `info.*` id, to `rf.frequency`, `trace.fft_size`,
  `clock.master_rate` or to a `status.*` sensor is `rejected` "read-only"; `rf.sample_rate` and
  `rf.bandwidth` are settings and are not in this list; `rf.rssi` is rejected read-only where it exists, which
  `ASoapyFrequencyCorrectionAndRssiViaLibiio` covers on the Pluto over `ip:`).
- `ASoapyPlacesTheLoOutsideTheWindow` (after a window write the read-back `rf.frequency` — the LO — lies outside
  `sweep.start … sweep.stop`, at least the guard away from the nearer edge, and the derived rate holds the window in the
  usable band: `span + guard ≤ 0.8 · rate / 2`).
- `ASoapyTraceFrameAxisIsTheWindow` (the trace frame's `x` grid is exactly `sweep.start … sweep.stop`, with the bin centres
  inside the window as its count).
- `ASoapyTheFakeDcSpikeStaysOutsideTheFrame` (the fake adds a DC spike at the LO; with the LO outside the window the cropped
  frame's peak is the generated tone and the LO's frequency is not on the frame's axis).
- `ASoapyRbwSetsTheFftSizeAndReadsBackTheResolvedValue` (an `rbw` write sets the power-of-two FFT size closest to
  ENBW · rate / rbw within 256–16384; the read-back `rbw` is the resolved number ENBW · rate / fft_size and the entry is
  `coerced` when it differs from the request).
- `ASoapyRefLevelAndDisplayRangeArePluginSideValues` (defaults 0 dBFS and 100 dB; writes apply and read back; the settings
  sequence does not rise — they are not `shapes_data`).
- `ASoapyCenterAndSpanKeepEachOther` (the window entries act in request order: `start` keeps the stop, `stop` keeps the
  start, `center` keeps the span, `span` keeps the center; an inverted window collapses onto the written edge with span 0 and
  every window entry reads back `coerced`; a negative `sweep.span` rejects every window entry and sends nothing).
- `ASoapyDerivesTheRateAboveARangeGap` (a window whose `f_min` falls inside the fake's sample-rate range gap derives the
  rate at the next range above the gap, 20 MHz + 1).
- `ASoapyDriverRejectsABadAddress` (a non-`soapy` plugin, an unknown locator key or option, a missing driver, and a `driver`
  that is not in the plugin's list are `invalid_argument`; no device is made).
- `ASoapyIdleStopsTheHardwareStream` (the first `acquire` sets up and activates the stream (§2c: the open writes nothing);
  `idle` deactivates it without closing it, and the next `acquire` re-activates the same handle).
- `ASoapyWriteWhileIdleKeepsTheStreamIdle` (a channel write after `idle` sets the stream up again but does not activate it;
  the next `acquire` does).
- `ASoapyRateWriteDoesNotRebuildTheStream` (a window write that moves the rate leaves the stream set up once: SoapyLMS7
  restarts its own streams in `setSampleRate`).
- `ASoapyAFailedStreamRebuildKeepsThePreviousChannelSet` (a failed stream setup under an `rf.mimo` or `channel` write
  fails the write; the previous values are reported and the stream runs on the previous channel).
- `ASoapyAFailedRebuildAndRestoreRecoverAtTheNextAcquire` (the restore fails too: the error says so and the next
  `acquire` sets the previous stream up).
- `ASoapyARefusedOversamplingRatioLeavesThePreviousOneSet` (a ratio the device fails on is `rejected` and the previous one
  written back).
- `ASoapyDropsTheSettlingTimeAfterAWrite` (the blocks within 1 ms of the stream time of a write are not delivered).
- `ASoapyReportsTheMaximumInputOfItsDriver` (`max_input_level` is 10 dBm for `lime`, 2.5 for `plutosdr`, absent for
  another driver; read-only, not `shapes_data`).
- `ASoapyChannelWriteRebuildsTheSchemaOfTheNewChannel` (the fake's second channel reports another gain element and antenna
  list: the write rebuilds the stream, the schema follows the new channel, and `schema_changed` is set).

Wide windows swept in steps (§3b step 8), on the fake (its highest rate 61 MS/s, so one capture at RBW
10 kHz holds 24.17 MHz):

- `ASoapySweepsAWindowWiderThanOneCaptureInSteps` (a window of 3.5 captures — span `3.5 · 24.17 MHz` — sweeps 5 equal steps,
  each step's LO outside its sub-window at least the 6 MHz near-LO strip away (§3b step 8), and the window write reads back
  `applied`, not clamped).
- `ASoapyTheSteppedTraceFrameAxisIsTheWindow` (the stepped frame's `x` is `Grid{start, stop, M}` with M the bin centres of
  the whole window, the sub-windows tile it with no gap or overlap at the seams, and the frame carries `overload` (§3)).
- `ASoapyASteppedToneLandsInTheRightBin` (a tone placed in the 3rd sub-window reads at its bin in the stitched frame, at the
  level the rectangular window gives).
- `ASoapyTheSteppedFrameHoldsNoDcSpike` (the fake's DC spike at each step's LO appears in no step: the stitched frame peaks on
  the tone, not on a spike, and no step's LO sits on the frame's axis).
- `ASoapyTheSteppedSweepReportsProgressRisingToOne` (the sweep reports its progress once per step — 5 times for the 5-step
  window — the fraction rising to 1).
- `ASoapyMaxTracePointsCoercesTheRbw` (an `rbw` that would give more than `max_trace_points` = 32768 points is `coerced` up
  to the smallest RBW that fits, read back as a number).
- `ASoapyCloseDuringASteppedSweepReturnsWithin200Ms` (a `read_stream` that blocks; a `close` during the 2nd step's read
  returns within 200 ms).
- `ASoapyAWriteDuringASteppedSweepDropsThePartialSweep` (a write during a stepped sweep drops the partial sweep — no frame is
  delivered — and the next acquire starts the sweep again).
- `ASoapyTheSteppedSweepDeliversNoIqUntilTheWindowFitsOneCapture` (the `iq` stream delivers no frames while the window is
  stepped and resumes when the window fits one capture again).

The trace settings (§3), on the fake:

- `ASoapySweepPointsAboveTheBinCountIsCoerced` (a `sweep.points` write above the window's bin count is `coerced` to the bin
  count and reads back as a number; at or below it the write applies; the frame holds `min(sweep.points, M)` points).
- `ASoapyTheDetectorCombinesTheBinsIntoThePoints` (peak, neg_peak, sample and rms on a known spectrum — a tone between the
  point centres: the peak group keeps it at 0 dBFS, the sample group's middle bin misses it, neg_peak never reads it, and
  rms reads the group's power mean).
- `ASoapyMaxHoldKeepsAToneThatIsGoneInLaterFrames` (the held frame keeps the tone's 0 dBFS after later frames lost it).
- `ASoapyMinHoldKeepsTheLowestLevelAcrossFrames` (the held frame keeps the running minimum: the tone's point reads the
  later, lower frames).
- `ASoapyTheAverageLowersTheNoiseSpreadAndKeepsTheMean` (the fake's noise: the point-to-point spread of the floor drops
  under the average of N frames, the mean power stays).
- `ASoapyAWindowWriteRestartsTheHoldAndAverage` (a `shapes_data` write — the settings sequence rises — clears the held and
  averaged state).
- `ASoapyTheModeWriteRestartsTheHoldAndAverage` (a write of `trace[1].mode`, also when its value does not change, clears
  the held and averaged state).
- `ASoapyTheSteppedSweepWithMaxHoldKeepsTheTone` (the hold acts on the whole stitched frame: a tone of the first sweep is
  still held after a second, tone-less sweep).

Zero span (§3b step 7), on the fake:

- `ASoapyZeroSpanFrameCarriesATimeAxis` (the zero-span frame's `x` is `Grid{0, sweep_time, P}` in `s`, the levels finite
  dBFS, the LO below the center, the provenance carrying the sweep's settings, and the frame carries `overload` (§3)).
- `ASoapyZeroSpanToneWithKnownAmGivesAKnownEnvelope` (a tone with a known AM modulation gives an envelope whose spread
  matches the modulation depth).
- `ASoapyZeroSpanBurstGivesItsOnTimeWithinOneDisplayPoint` (a burst of known length gives its on-time within one display
  point).
- `ASoapySweepTimeWriteIsClampedAndReadsBack` (a `sweep_time` write outside 0.01–600 s is `coerced` to the nearest limit
  and reads back).

The receive controls (§3b step 4, §4), on the fake:

- `ASoapyFixedSampleRateConstrainsTheSpan` (with `rf.sample_rate.auto` off and the rate at 10 MS/s, a window whose span
  exceeds `0.4 · rate − guard` is `coerced`: the span shrinks to the limit around the same center and the window
  entry reads back `coerced`; a window wider than one capture is clamped, never stepped).
- `ASoapySampleRateWriteTurnsTheAutoOffAndApplies` (a `rf.sample_rate` write while the auto is on turns it off, sets
  the rate and reads it back; the derivation runs on the fixed rate).
- `ASoapySampleRateOutsideTheRangeIsCoerced` (a rate write outside the fake's `getSampleRateRange` is `coerced` to the
  nearest limit and carries the value applied).
- `ASoapyFixedBandwidthIsWrittenAndReadBack` (with `rf.bandwidth.auto` off, the derivation writes the fixed bandwidth
  instead of the rate-following one; a write outside the device's bandwidth bounds is `coerced` to the nearest limit).
- `ASoapyOversamplingWritesReadsBackAndRejectsOtherValues` (the Lime fake: a `rf.oversampling` write of an allowed
  ratio reaches `write_device_setting(OVERSAMPLING)` and reads back; a value outside the allowed list is `rejected`).
- `ASoapyRewritesTheGfirPassbandWithEveryNewBandwidth` (with `rf.gfir` on, a later `rf.bandwidth` or window write
  writes `ENABLE_GFIR_LPF` with the new bandwidth).
- `ASoapyMimoSwitchedOnLaterGivesBothChannelsTheReceiveSettings`, `ASoapyMimoDoesNotWriteWhatWasNeverSet` (`rf.mimo`
  switched on writes the receive settings made before to both channels, and nothing that was never set).
- `ASoapyARejectedEntryCarriesTheValueTheDeviceHolds` (the value and the text of a rejected entry; an unknown action is
  `invalid_argument`) and `ASoapyKeepsTheReceiverControlsApartFromTheReadOuts` (the schema groups).
- `ASoapyGfirWriteReadsBack` (the Lime fake: `rf.gfir` on writes `ENABLE_GFIR_LPF` with the current bandwidth and reads
  back on; off writes `DISABLE_GFIR_LPF` and reads back off).
- `ASoapyDcOffsetModeWriteReadsBack` (the Lime fake: `rf.dc_offset_mode` reaches `set_dc_offset_mode` and reads back;
  the Pluto fake over `ip:`: the write reaches the libiio `bb_dc_offset_tracking_en` and `rf_dc_offset_tracking_en`
  together and the read comes from them).
- `ASoapyManualDcOffsetAndIqBalanceRoundTrip` (the Lime fake: a write of `rf.dc_offset.re`/`.im` reaches
  `set_dc_offset` with the complex value and reads back; the same for `rf.iq_balance.re`/`.im` and `set_iq_balance`).
- `ASoapyAgcModeOnThePluto` (over `usb:` the schema carries `manual` and `slow_attack` only, the write reaches
  `set_gain_mode` and the read comes from `get_gain_mode`; over `ip:` all four choices reach the libiio
  `gain_control_mode` and read back from it).
- `ASoapyClockSourceAndReferenceRate` (the Lime fake: a `clock.source` write reaches `set_clock_source` and reads back;
  a `clock.reference_rate` write reaches `set_reference_clock_rate`; a write to `clock.master_rate` is `rejected`
  "read-only"; on the Pluto fake the three are absent).
- `ASoapyFrequencyCorrectionAndRssiViaLibiio` (the Pluto fake over `ip:`: an `rf.freq_correction` write reaches the
  libiio `xo_correction` and reads back; an `rf.iq_tracking` write reaches the libiio `quadrature_tracking_en` and
  reads back; `rf.rssi` reads the libiio `rssi` of `ad9361-phy` `voltage0` and a write to it is `rejected` "read-only").
- `ASoapyLibiioParametersAreAbsentOverUsb` (the Pluto fake without a libiio context: the schema carries no
  `rf.freq_correction`, `rf.rssi`, `rf.iq_tracking` or `rf.dc_offset_mode`, and `agc.mode` carries the two module
  choices).
- `ASoapyStatusSensorsAreReadAndPoll` (the Lime fake: the schema carries `status.clock_locked`, `status.temperature`
  (from the `lms7_temp` sensor) and `status.lo_locked` with the device's types and units, `read` answers their values; a changed sensor value is reported
  with `Sink::changed` in an `acquire` after the poll interval passes on the `ManualClock`, and the settings sequence
  does not rise. The Pluto fake: `status.temperature` from `ad9361-phy_temp0`, `status.board_temperature` from
  `xadc_temp0` and the supply sensors from the module's list).
- `ASoapyCalibrateRxAction` (the Lime fake: `run("calibrate_rx")` writes `CALIBRATE_RX` on the current channel with the
  current bandwidth clamped to 2.5–120 MHz; the Pluto fake carries no such action).
- `ASoapyInfoHwSerialAndFwVersion` (the Pluto fake: `info.hw_serial` and `info.fw_version` read from `hardware_info`;
  the Lime fake carries neither).
- `ASoapyMakesNoTransmitCall` writes every receive-chain setting as well (§2b invariant: no call with `SOAPY_SDR_TX`,
  every stream with `skipCal=true`); `rf.sample_rate` and `rf.bandwidth` are settings, not in the read-only list (§4);
  `rf.frequency` and `trace.fft_size` are rejected.

MIMO (§3, the `rf.mimo` rule of §4), on the Lime fake:

- `ASoapyMimoIsOfferedOnlyOnATwoChannelLime` (the parameter is offered on the Lime with two RX channels and absent on a
  one-channel fake and on the LibreSDR's; the offered one is a boolean reading back false).
- `ASoapyMimoWriteSetsTheStreamUpOnBothChannels` (the toggle sets the stream up on {0, 1} in the wire format with
  `skipCal=true`, the schema's streams carry `rx[1]`/`rx[2]` and `trace[1]`/`trace[2]` in order, and the write reports
  `schema_changed`).
- `ASoapyMimoFramesCarryBothChannelTones` (the `iq` frame's `rx[1]` and `rx[2]` hold each channel's tone sample for
  sample, and the `trace` frame's `trace[1]` and `trace[2]` peak at each tone's bin at the level its amplitude gives).
- `ASoapyMimoWritesGainAndAntennaToBothChannels` (the gain, its element and the antenna are written to both channels
  and read back `applied` with the value).
- `ASoapyMimoReportsCoercedWhenTheChannelReadBacksDiffer` (the second channel answering another gain or antenna makes
  the write `coerced` and carries the first channel's read-back).
- `ASoapyMimoWritesTheCorrectionsToBothChannels` (the DC offset mode, the DC offset and the IQ balance are written to
  both channels and read back).
- `ASoapyMimoRejectsChannelWrites` (a `channel` write while it is on is `rejected` with the reason and rebuilds nothing;
  the channel reads back as the plugin holds it).
- `ASoapyMimoToggleRebuildsTheStream` (the toggle deactivates, closes and sets the stream up again — activating when it
  runs — and sets `schema_changed`; toggling back leaves the single channel).
- `ASoapyMimoSteppedSweepDeliversBothChannels` (the wide window in MIMO: each step reads both channels and the stitched
  frame carries `trace[1]` and `trace[2]`, each at its tone's bin).
- `ASoapyMimoZeroSpanFrameCarriesBothChannels` (the zero-span frame carries both channels' envelopes on the same time
  axis, each at the level its tone's amplitude gives).
- `ASoapyMimoHoldsEachChannelSeparately` (with max hold on, each channel's frame keeps its own tone's peak and holds no
  peak of the other channel's).
- `ASoapyMimoCalibrateRxWritesBothChannels` (`calibrate_rx` writes `CALIBRATE_RX` on both channels while it is on).
- `ASoapyMimoConvertsBothChannelsOfACs16Stream` (a `CS16` stream fills one buffer per channel; both are converted, in the
  continuous run and in a stepped sweep).

### Hardware tests

The tests need only the LimeSDR attached; a test whose LimeSDR is not found skips with a message naming it. No test
depends on a signal at an RF input: the inputs are terminated, and a test that needs a tone switches on the chip's RX test
signal (the channel setting `TSG_NCO` = 8, written through the `Soapy` interface the test keeps: a tone near full scale an
eighth of the sample rate above the LO, in place of the ADC's samples). The rate tests (`...StreamsTenSecondsOfIq...` and `...FindsTheHighestSustainableSampleRate`) are
**measured in a Release build**: a Debug build's unoptimized FFT is host-bound, so there the no-gap and continuity
assertions still hold but the measured throughput says nothing about the device.

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `ALimeSdrIsDiscovered` | basic | `soapy:driver=lime` (or the serial form) is listed with the unit's serial and a label naming the LimeSDR |
| `ALimeSdrOpens` | basic | opens, `info.hardware` names the unit (`info.serial` is empty on this device, §4), prints the serial and the ranges |
| `ALimeSdrReadsBackEverySetting` | basic | writes each writable setting (the window, `rbw`, `gain`, `gain.<element>`, `antenna`, `channel`, `trace.window`, `ref_level`, `display.range`) to a valid value and reads it back `applied` or `coerced`, never `rejected`; prints the coercions |
| `ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap` | basic | a window that derives 10 MS/s (span `0.4 · 10 MHz − guard` at RBW 10 kHz), 10 s of `iq`: blocks arrive with no `gap` and consecutive `x`; prints the block count and the mean rate |
| `ALimeSdrFindsTheHighestSustainableSampleRate` | basic, `hw_long` | steps windows that derive 10, 15, 20, 25, 30, 40, 50, 61.44 MS/s (span `0.4 · rate − guard`), 10 s each, and stops at the first rate that is not sustained; asserts the window write was `applied` and prints the rate the chip reads back; a step is sustained when it has no `gap` and the measured rate is ≥ 0.98 × the read-back one, measured after the first 100 ms; prints every step and the highest sustained rate in MS/s and MB/s of CF32 |
| `ALimeSdrTraceFrameAtOneHundredMHz` | basic | the test writes the whole 99–101 MHz window; a `trace` frame of it: `N` bins, dBFS, finite, the axis exactly the window and the LO outside it |
| `ALimeSdrZeroSpanFrameHasATimeAxis` | basic | the zero-span window at 100 MHz (span 0, `sweep_time` 0.5, 101 points): one `trace` frame whose `x` is `Grid{0, 0.5, 101}` in `s` and whose levels are finite dBFS, the LO below the center — no assertion on what the RF input sees |
| `ALimeSdrZeroSpanAtTheTestToneAgreesWithTheSpectrumPeak` | basic | with the test signal on, RBW 100 kHz and fixed rates of 16 and 8 LO guards: the spectrum's peak and the median of the zero span at that frequency (a 0.1 s sweep) agree within 1.5 dB |
| `ALimeSdrSteppedFrameAxisIsTheWindow` | basic | the window 70–1000 MHz at RBW 100 kHz: one stitched `trace` frame (§3b step 8) whose x axis is exactly 70–1000 MHz and whose levels are finite dBFS — no assertion on what the RF input sees, the seams are `ALimeSdrTracesAWindowWiderThanOneCapture` |
| `ALimeSdrTraceFrameShowsTheTestToneAtItsFrequency` | basic | the window 96–104 MHz at RBW 10 kHz, `rf.dc_offset_mode` off: the axis is exactly the window, the LO at least the guard (§3b step 2) below it, and the first 100 kHz stay within 20 dB of the median (the LO's spike is outside); with the test signal on, the peak is above −3 dBFS at `rf.frequency + rf.sample_rate / 8` |
| `ALimeSdrTracesAWindowWiderThanOneCapture` | basic | the window 70–1000 MHz at RBW 100 kHz on `LNAW`: a stitched `trace` frame (§3b step 8) whose x axis is exactly 70–1000 MHz; over 8 sweeps no step's noise floor (25th percentile) stands 4 dB above the same step's median over the sweeps (a block carrying the retune does), and over the mean power the floor at each seam is within 8 dB across it; then with the test signal on, every step shows a tone above −6 dBFS at `sub_start − 6 MHz + rate / 8`; prints the step count, the point count, the sweep time and the largest floor bump |
| `ALimeSdrMaxHoldIsAtLeastClearWrite` | basic | the window 88–108 MHz at RBW 10 kHz: after a clear-write frame, max hold over 2 s — the held frame is ≥ the clear-write frame that started the hold at every point (a fresh hold starts empty, so its first frame is a clear-write frame and the hold never loses its peak). A strict per-point comparison against a frame taken before the hold is printed as a diagnostic, not asserted: one older frame sits below a 2 s maximum only where its own noise excursion beat the hold's maximum — about one point in sixty of the floor — so the assertion would fail on correct code |
| `ALimeSdrAverageLowersTheFloorSpread` | basic | the same window: the average of 20 frames lowers the noise floor's point-to-point spread — the standard deviation of the differences of adjacent floor points, the floor being the points at or below the clear-write frame's median — by at least 2× against a clear-write frame; prints both spreads |
| `ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms` | basic | in a `DeviceRunner` with a `SteadyClock`, `close()` during acquisition returns within 200 ms; the stream is closed on every path |
| `ALimeSdrReadsBackEveryReceiveControl` | basic | writes each writable receive-control setting — `rf.sample_rate.auto` off and a fixed `rf.sample_rate`, then a window wider than the fixed rate holds (the span coercion of §3b step 4, read back `coerced`), a fixed `rf.bandwidth`, the `rf.oversampling` ratios the chip accepts at the fixed rate (0–16; ratio 32 needs a 640 MHz master clock and is `rejected`; ratio 16 stays and a rate write still applies — §7), `rf.gfir` on and off, `rf.dc_offset_mode`, `rf.dc_offset.re/.im`, `rf.iq_balance.re/.im`, `clock.source`, `clock.reference_rate` — reads each back `applied` or `coerced`, never `rejected`, and restores the start state at the end and on failure (the fixture); after each change one `trace` frame arrives with the right shape (its x axis exactly the window, its levels finite dBFS); prints the coercions and the read-only `clock.master_rate` |
| `ALimeSdrStatusSensorsAreRead` | basic | reads `status.clock_locked`, `status.temperature` (the `lms7_temp` sensor) and `status.lo_locked` and prints the values and their units; read-only, nothing to restore |
| `ALimeSdrDcOffsetModeChangesTheCentreBin` | basic | the DC component of the `iq` stream — the mean of the samples of LO-centred blocks, the centre bin of the LO — measured with `rf.dc_offset_mode` on and off over ~1 s each on `LNAW`: the mode-off bin is at least 5× the mode-on one (the bench measures about 57×, §7) |
| `ALimeSdrMimoDeliversBothChannels` | basic | `rf.mimo` on, the same gain and `LNAW` on both channels: every `iq` frame carries both channels, the stream delivers at the configured rate (≥ 0.9× the read-back one over 5 s) and the two noise floors agree within 6 dB; with the test signal on the second channel only, `trace[2]` peaks above −3 dBFS and `trace[1]` stays below −40 dBFS; five 100 MHz stepped sweeps come within 10 s with the tone clean (under a tenth of the points above −40 dBFS) |

The generator's tests on the LimeSDR (suite `LimeTransmit`, label `hardware`; every teardown switches the output off
and reads the TX gains back from the driver). They assert read-backs, states, underruns and the chip's RX test signal,
nothing received from outside:

| Test (`LimeTransmit`) | What it expects |
| --- | --- |
| `TheOutputSwitchesOnAndOffAndTheChipFollows` | the gain and the TX LO as written; 1 s alone without an underrun; a receiver starting under the running output delivers; off leaves the gains lowest |
| `EveryControlReadsBackWhileTheOutputIsOn` | frequencies from 1 MHz to 3.8 GHz, the offset, the level, the four waveforms and their settings, both gain elements in steps of 0.85 dB, every antenna and bandwidths read back; the output stays on without a fault |
| `TheReceiverKeepsItsLoWhileTheTransmitterMoves` | with the two LOs brought together and apart again, the chip's RX LO stays the one the plugin reads |
| `ReceivingKeepsItsRateAndItsSignalWhileTransmitting` | the test tone stands at its frequency before, during and after the output, also after a rate change; 10 s at 2.56 MS/s hold the rate (within 2 %) without an underrun |
| `TheTwoChannelReceiverAndTheOutputSwitchInEitherOrder` | each channel keeps its own test tone through switch-on under `rf.mimo`, `rf.mimo` and `channel` writes under the output, a rate change, off and on |
| `AnOversamplingWriteKeepsTheReceiversRate` | after the output was on, `rf.oversampling` writes leave the test tone at its frequency and the chip's RX rate the one that reads back |
| `TheOutputIsOffAfterCloseWhileReceiving` | a close with the output on and `rf.mimo` on leaves the TX gains lowest, read through a second handle on the driver |

### Bench measurements

Measured on the bench unit (LimeSDR-USB 9070602503135, LimeSuite 23.11, SoapySDR 0.8.1) on 2026-12-11 in a Release build;
with the window table, the in-place shift and the trace bound (§3) the host keeps up with the device up to 50 MS/s.

- **Sustainable sample rate (CF32), the steps of §5, 10 s each, first 100 ms skipped:** asked 10 → device reads 10.00,
  measured 10.00 MS/s (80 MB/s), 0 gaps, sustained; 15 → 15.00/15.00 (120), 0 gaps; 20 → 20.00/20.00 (160), 0 gaps;
  25 → 25.00/25.00 (200), 0 gaps; 30 → 30.00/30.00 (240), 0 gaps; 40 → 40.00/39.99 (320), 0 gaps; 50 → 50.00/49.99 (399.9),
  0 gaps; 61.44 → 61.44/61.43 (491.4), **1 gap**, not sustained. **The highest sustained rate is 50 MS/s = 400 MB/s of CF32**,
  and the run stops there.
- **Repeated on 2026-12-23** (Release, idle machine, the radio behind four USB hubs): 10 to 50 MS/s sustained with 0 gaps; 61.44 →
  60.45 with 4738 gaps. The process used 43 % of one core there, and `SoapySDRUtil --rate=61.44e6` without RFBench gets
  56.8 MS/s on the same port: the limit is the link and its driver, not the host.
- **A receive filter of 30–34 MHz** fails to tune now and then ("MCU error 2 (CGEN tune failed)", 19 of 40 rate writes at
  30 and 32 MS/s; none of the other widths from 16 to 62 MHz in 12 tries each). The plugin then sets a filter 1.2 times
  as wide, which reads back: with that, 0 of 40 writes failed. The sample rate is right either way.
- **Two channels (2026-12-23):** the link carries 2 × 30.72 MS/s with 0 gaps. At 2 × 61.44 it drops samples inside the blocks: the
  chip's test tone, clean in 16 of 848 points of a 100 MHz sweep at 30.72 MS/s, smears over 384–460 of 834. The sweep takes
  1.2 s for 17 steps, 70 ms a retune; one channel at 61.44 MS/s takes 0.22 s for 6 steps, its tone clean.
- **Retuning two channels.** The receivers share one LO. LimeSuite 23.11 tunes them one by one, and while they differ it puts the
  LO between them and sets the sample rate anew (`LMS7_Device::SetFrequency`), which stalls the stream for 0.3 s a step. The
  `Soapy` wrapper gives the second channel its frequency first, by the `RF` component; below 30 MHz, where LimeSuite mixes
  digitally, it does not.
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
- **Tracking (2026-12-24, TX not cabled, RX terminated):** 10 MS/s with no underrun; 21 ms a sweep of 2 MHz, about 3 s
  one of 100 MHz; the output goes off when the sweep stops. What the receiver reads is the chip's own leakage, so level,
  flatness and settling after a retune of the two LOs are unverified.

## 6. The `plutosdr` driver (LibreSDR)

The `plutosdr` driver (SoapyPlutoSDR 0.2.2, libiio 0.26, SoapySDR 0.8.1) is in the plugin's driver list (§1). The bench
unit is a **LibreSDR** (AD9363, Pluto-compatible firmware, USB `0456:b673`), attached over USB and over Ethernet
(`libre.local` = 192.168.1.10, host side 192.168.1.20/24). Everything of §1–§5 holds: the same seam (§2a), the same
transmit rules (§2b), the same generator (§4a), the same schema ids, labels, units and tags (§4, the consistency rule of device model §5), the
same streams and acquire (§3). This section lists what differs. The module facts are cited from the installed module's
sources; a fact that only a measurement can settle is in "Bench measurements" below.

### 6a. Address and discovery

- Address: `soapy:driver=plutosdr,uri=<uri>`, where `<uri>` is the unit's libiio context URI — `usb:3.45.5` (USB) or
  `ip:libre.local` (Ethernet). `open` passes `uri` to `SoapySDR::Device::make` as a kwarg; the module opens the context
  from it (constructor, PlutoSDR_Settings.cpp:19-22). The locator keys `driver`, `serial` and `uri` are accepted on any
  driver address and passed through; `serial` is the lime locator and the plutosdr module ignores it (it reads `uri`, or
  `hostname`, which the plugin does not expose), so `soapy:driver=plutosdr,serial=…` opens the module's default context
  (USB). An address option (`?…`) is still `invalid_argument` for every driver (§1).
- Discovery: `SoapySDR::Device::enumerate("driver=plutosdr")` lists the LibreSDR twice — once per transport — with the
  kwargs `device`, `uri` and `label` (`PlutoSDR #0 usb:3.45.5`, `PlutoSDR #0 ip:libre.local`) and no `serial` and no
  `name` (PlutoSDR_Registration.cpp:94-134). The plugin turns each into `Found{address "soapy:driver=plutosdr,uri=<uri>",
  label <the module's label>, serial "", in_use}`. The label shows the transport, so the user can tell the two entries
  apart; the display-name rule holds — label plus a short serial, and a plutosdr device has no serial in the
  enumeration, so its display name is the label.
- Cost of a round: one enumeration with the device present takes about 1.6 s — the module scans `local`, then
  `usb=0456:b673` after a deliberate 500 ms sleep that keeps it from racing other drivers' USB enumeration
  (PlutoSDR_Registration.cpp:27-77), then `ip` (the network/mDNS scan). The module caches its results in a process-wide
  static (PlutoSDR_Registration.cpp:10-14), so every round after the first in one server process returns the cache at
  once. The device list discovers 2 s after each round: the first round pays the scan, the later ones do not, and a
  device unplugged mid-run stays listed until the server restarts — the module's cache, which the plugin does not patch.
- Discovery never calls `make`: the enumeration only opens and destroys a libiio context to check that the device carries
  `ad9361-phy`, `cf-ad9361-lpc` and `cf-ad9361-dds-core-lpc` (PlutoSDR_Registration.cpp:116-138). The constructor's writes
  (§6c) happen once per open device, at `open`, so the plugin never opens a second session on the same device.
- One session per process: the module holds its libiio context in a file-static that the first `make` creates and the
  first destructor destroys, reused by every later `make` regardless of its `uri` (PlutoSDR_Settings.cpp:6, 17-28, 63-67).
  Two plutosdr addresses open at once would therefore share one context and the first close would leave the other device's
  pointers dangling. The plugin holds at most one plutosdr device per process: a second `open` of a plutosdr address while
  one is open returns `Error{Code::busy}` naming the module's single context. An address without `uri` opens the module's
  default context (USB, PlutoSDR_Settings.cpp:26).
- The serial: the module's `getHardwareInfo` carries the libiio context attributes, `hw_serial` among them
  (PlutoSDR_Settings.cpp:102-107), but no `serial` key — so `info.serial` is empty and the enumeration carries no serial;
  the unit is identified by its `uri`.

### 6b. Schema from the device's ranges

The schema carries the parameters of §4 that the module's Soapy calls report — the base set below; its ranges and lists
are the device's own, read at open. The rows the module does not report travel differently: the libiio-backed ones
(`rf.freq_correction`, `rf.rssi`, the `fast_attack`/`hybrid` choices of `agc.mode`) exist only over `ip:`, where the
plugin holds its own libiio context, and are absent over USB (§6f). The bench (2026-12-14) found the LibreSDR's firmware
does not carry the DC/IQ tracking attributes at all, so `rf.dc_offset_mode` and `rf.iq_tracking` are absent on it on
both transports (§7); the module's temperature and supply sensors (PlutoSDR_Settings.cpp:199-241) are carried per §4 on
both transports, except the `adm1177` pair the device does not have, which reads back empty and carries no value (§7):

| Id | What the device reports (source) |
| --- | --- |
| `rf.frequency` | 70 MHz – 6 GHz (`getFrequencyRange`, PlutoSDR_Settings.cpp:531-535) |
| `rf.sample_rate` | 25e6/384 ≈ 65.1 kHz – 61.44 MHz with libad9361, 25e6/96 ≈ 260.4 kHz – 61.44 MHz without (`getSampleRateRange`, PlutoSDR_Settings.cpp:647-663) |
| `rf.bandwidth` | the module's discrete list 0.2, 1, 2, …, 10 MHz (`listBandwidths`, PlutoSDR_Settings.cpp:703-719); SoapySDR's default `getBandwidthRange` turns it into one range per value — the schema carries those ranges, a write is clamped into the list's overall bounds and the device's own rounding reads back as a coercion (§3b step 4, §4) |
| `gain` | 0 – 73 dB (`getGainRange` RX, PlutoSDR_Settings.cpp:461-467) |
| `gain.pga` | the single element `PGA` (`listGains`, PlutoSDR_Settings.cpp:377-382), 0 – 73 dB |
| `antenna` | one choice, `A_BALANCED` (`listAntennas` RX, PlutoSDR_Settings.cpp:327-333); `getAntenna` reports `A_BALANCED` without reading the device (PlutoSDR_Settings.cpp:350-362), so an antenna write reads back applied |
| `channel` | 0 – 0: `getNumChannels` returns 1 in both directions (PlutoSDR_Settings.cpp:117-120), so a write to another channel is coerced to 0 (device model §4.2) |
| `trace.fft_size`, `trace.window` | `trace.fft_size` is the derived FFT size (§3b step 5), `trace.window` the plugin-side choice (§4) |
| `info.driver`, `info.hardware` | `PlutoSDR`, `ADALM-PLUTO` (PlutoSDR_Settings.cpp:76-84) |
| `info.serial` | empty: the module reports no `serial` key (§6a) |
| `info.name` | the hardware key `ADALM-PLUTO`: the module reports no `name` key, so the plugin falls back to the hardware key (§6a) |

**Lowest rate.** The sample rate range starts at 521 kS/s, not at the module's 25e6/384. Below 25/48 MS/s
SoapyPlutoSDR asks the FPGA to decimate and interpolate by 8, which the LibreSDR does not do: the receiver delivers and
the transmitter plays at 8 times the rate that reads back.

### 6c. Calibration and safety

**Calibration, from the module's source (not by experiment):** SoapyPlutoSDR 0.2.2 contains no calibration code — no libiio
calibration call, no libad9361 calibration function, no write to any calibration attribute (a search of
PlutoSDR_Registration.cpp, PlutoSDR_Settings.cpp, PlutoSDR_Streaming.cpp and SoapyPlutoSDR.hpp matches none of them). No
RX call the plugin makes — `setFrequency`, `setSampleRate`, `setBandwidth`, `setGain`, `setAntenna`, `setupStream`,
`activateStream`, `readStream` — therefore triggers an AD9363 calibration from the module side, and none drives the TX
path. (`setSampleRate` may load a decimation FIR through libad9361's `ad9361_set_bb_rate`, PlutoSDR_Settings.cpp:596-599:
a filter load, not a calibration. What the device's own firmware does on its own is outside the module's source; the
module neither triggers nor performs a calibration, and a calibration emits nothing over the air — the AD9363's RX
calibration routes the TX path inside the chip.)

**The module's own TX-direction write** is in the constructor (`make`): `setAntenna(SOAPY_SDR_TX, 0, "A")` writes the TX
`rf_port_select` register (PlutoSDR_Settings.cpp:46), which emits nothing. An RX `setupStream` powers the RX LO up and
`closeStream` powers it down; only a TX `setupStream` powers the TX LO (PlutoSDR_Streaming.cpp:115-116, 127-128, 148-149,
160-161), and closing that stream powers it down again (read back on the LibreSDR).

**TX gain.** The module's `PGA` element runs 0…89 dB: 0 is the chip's largest attenuation, 89 dB, and 89 is none.

**What a killed process leaves** on the LibreSDR: the TX LO powered, the TX gain as it was, and no samples once the
buffer is gone, so only LO leakage at that gain leaves TX1A. This stays until the next open (or a power cycle): opening a
plutosdr device writes the lowest TX gain and sets up and closes a TX stream, which powers the TX LO down.

### 6d. Streams, formats and gaps

- The module always reads CS16 from the device (12-bit LSB-aligned int16 I/Q, full scale 2048,
  `getNativeStreamFormat`, PlutoSDR_Streaming.cpp:26-35) and converts in the host per the requested format: `CF32` in its
  own per-sample loop (`recv`, PlutoSDR_Streaming.cpp:406-415), `CS16` as a memcpy (PlutoSDR_Streaming.cpp:401-404). It
  supports `CF32`, `CS16`, `CS12` and `CS8` (`getStreamFormats`, PlutoSDR_Streaming.cpp:14-24); the wire traffic is the
  same for `CF32` and `CS16` — the format only moves the int16 → complex float conversion between the module and the
  plugin.
- The plugin converts a `CS16` block to full-scale complex floats itself (divide by 2048, the module's native RX full
  scale, `getNativeStreamFormat`, PlutoSDR_Streaming.cpp:26-35); the `Soapy` seam has no native-format getter, so the
  full-scale constant lives in the plugin per driver and the seam stays as it is (§2a, no new interface). The format is
  per driver: lime keeps `CF32` (50 MS/s, §5); plutosdr measured `CF32` and `CS16` identical on both transports
  (8 MS/s = 64 MB/s, §6 "Bench measurements"), so it keeps `CF32` too. CS8/CS12 are not measured and not kept.
- Gaps: the module's `readStream` never reports `SOAPY_SDR_OVERFLOW` — any refill failure becomes `SOAPY_SDR_TIMEOUT`
  (PlutoSDR_Streaming.cpp:377-382) — and it sets no stream time (`readStreamStatus` returns `SOAPY_SDR_NOT_SUPPORTED`,
  PlutoSDR_Streaming.cpp:263-271, and `recv` never writes `timeNs`). The plugin therefore sees a loss only by the host's
  clock (§3), late and without its place. A short block is delivered as it comes.
- Close: `readStream` blocks in `iio_buffer_refill` for at most one buffer fill (the module targets ~60 fills/s,
  PlutoSDR_Streaming.cpp:273-295), so `close` during a read returns within 200 ms like on the LimeSDR (§2c).

### 6e. Tests

Unit tests (suite `Soapy`, on the fake's Pluto-like script — one channel, the `PGA` element, `A_BALANCED`, the module's
ranges, CS16 full scale 2048 — and the driver's fake enumeration):

- `ASoapyPlutoDiscoversTheUsbAndIpAddresses` — discovery lists the two URIs as two addresses with the module's labels and
  no serial.
- `ASoapyOpenBringsAPlutoRadioBackToFdd` — a fake whose `ensm_mode` reads `alert` over libiio reads `fdd` after the open,
  and the host got one warning naming `alert`.
- `ASoapyAPlutoReceiverThatRepeatsOneValueIsReportedUntilItDeliversAgain` — blocks of one value set
  `status.receiver_fault` and log one warning; a signal clears it.
- `ASoapyPlutoDiscoveryMakesNoDevice` — discovery touches nothing but the enumeration: no call into the `Soapy` interface,
  no `make`.
- `ASoapyPlutoBuildsTheSchemaFromItsRanges` — the schema's ranges, gain element and antenna choices come from the fake's
  Pluto-like ranges and lists.
- `ASoapyPlutoKeepsAWideRbwWithinItsSustainedRate` — zero span at RBW 300 kHz reads `coerced` and the rate stays at or
  below 8 MS/s.
- `ASoapyPlutoMakesNoTransmitCall` — over open, a write of every receive setting and an acquire, the only transmit calls
  are the switch-off at open, and every stream carried `skipCal=true`.
- `ASoapyPlutoConvertsCs16BlocksToFullScaleComplexFloats` — a `CS16` open delivers iq blocks as complex floats at the
  fake's 2048 full scale, and `setup_stream` carried `CS16`.
- `ACs16BlockAtTheModuleFullScaleCarriesOverload` — §3, §6d: the same blocks reach the 0.99 clip threshold after the
  conversion, and the frames made from them carry `overload`.

Hardware tests (`rfbench_hw_soapy`, suite `PlutoHardware`, `TIMEOUT` per test, skipped unless `RFBENCH_HARDWARE=1`),
parameterized by transport (`usb`, `ip`). The basic tier carries the label `hardware`; the advanced test
`PlutoTransmit` carries `hardware_rf` and skips unless `RFBENCH_RF_SETUP` names `libresdr_loopback_<dB>db` (dB ≥ 20). A
transmit test keeps the TX attenuation at 40 dB or more, set and read back before the output goes on. A variant skips — with a message naming the transport and
the address — when its transport is not found, and also when its address is listed but the open fails: the module's cache
can list a device that is no longer attached (§6a), and an open that fails then is the clean skip, not a failure. They open
the real `SoapySdr`; every test deactivates and closes the stream on every path, also on failure, and
has a time limit. The rate tests are measured in a Release build (§5's note holds).

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `APlutoSdrIsDiscovered` | basic | `driver.discover` lists this transport's address `soapy:driver=plutosdr,uri=…` with the module's label naming the transport |
| `APlutoSdrOpens` | basic | opens through the uri; `info.hardware` is `ADALM-PLUTO`; prints the (empty) serial, the ranges and the antenna choices |
| `APlutoSdrReadsBackEverySetting` | basic | writes each writable setting (the window, `rbw`, `gain`, `gain.<element>`, `antenna`, `channel`, `trace.window`, `ref_level`, `display.range`) to a valid value and reads it back `applied` or `coerced`, never `rejected`; prints the coercions |
| `APlutoSdrStreamsTenSecondsOfIqAtTwoMSpsWithNoGap` | basic | a window that derives 2 MS/s (span `0.4 · 2 MHz − guard` at RBW 10 kHz), 10 s of `iq`: blocks arrive with no `gap` and consecutive `x`; prints the block count and the mean rate |
| `APlutoSdrFindsTheHighestSustainableSampleRate` | basic, `hw_long` | steps windows that derive 1, 2, 2.5, 3, 4, 5, 6, 8, 10, 12, 15, 20, 25, 30 MS/s (span `0.4 · rate − guard`) in `CF32` and in `CS16`, 10 s each per format, each stopped at the first rate that is not sustained (no `gap` and the measured rate ≥ 0.98 × the read-back one, after the first 100 ms); asserts the window write was `applied` (the module reads back the rate it was given, PlutoSDR_Settings.cpp:569, 611); prints every step in MS/s and MB/s (MB/s = MS/s × 8, the CF32 payload, as in §5) and the highest sustained rate per transport and format |
| `APlutoSdrTraceFrameAtOneHundredMHz` | basic | the test writes the whole 99–101 MHz window; a `trace` frame of it: `N` bins, dBFS, finite, the axis exactly the window and the LO outside it |
| `APlutoSdrZeroSpanFrameHasATimeAxis` | basic | the zero-span window at 100 MHz (span 0, `sweep_time` 0.5, 101 points): one `trace` frame whose `x` is `Grid{0, 0.5, 101}` in `s` and whose levels are finite dBFS, the LO below the center — no assertion on what the RF input sees |
| `APlutoSdrTraceFrameWithATwoMegahertzWindow` | basic | a 2 MHz window (99–101 MHz), well inside what the sustained 8 MS/s holds (`0.4 · 8 MHz − guard`): the frame's x axis is exactly the window, the read-back LO lies outside it and no DC spike sits in the window; what reaches RX1A over the loopback is not asserted — the axis and the missing spike are all the test checks |
| `APlutoSdrSteppedFrameAxisIsTheWindow` | basic | the window 400–500 MHz at RBW 100 kHz: one stitched `trace` frame (§3b step 8) whose x axis is exactly 400–500 MHz and whose levels are finite dBFS — no assertion on what the RF input sees; the seams are `APlutoSdrTracesAWindowWiderThanOneCapture` |
| `APlutoSdrTracesAWindowWiderThanOneCapture` | basic | the window 400–500 MHz at RBW 100 kHz: one stitched `trace` frame (§3b step 8) whose x axis is exactly 400–500 MHz and whose noise floor at each seam is within a named tolerance of its neighbouring bins; prints the step count, the point count and the sweep time (recorded in §3b step 8) |
| `APlutoSdrCloseDuringAReadStreamReturnsWithin200Ms` | basic | in a `DeviceRunner` with a `SteadyClock`, `close()` during acquisition returns within 200 ms; the stream is closed on every path |
| `APlutoSdrSecondOpenIsBusy` | basic | with this transport's device open, a second `open` of any plutosdr address returns `Error{Code::busy}` naming the module's single context (§6a) and makes no second device; the guard sits before the real `SoapySDR::Device::make`, so the test runs on hardware, where it guards the module's actual single context |
| `APlutoSdrReadsBackEveryReceiveControl` | basic | writes each writable receive-control setting the schema carries on this transport — on both: `rf.sample_rate.auto` off and a fixed `rf.sample_rate` (then a window wider than the fixed rate holds, the span coercion of §3b step 4, read back `coerced`), and a fixed `rf.bandwidth`; over `usb`: `agc.mode` (`manual`, `slow_attack`) through the module; over `ip:`: all four `agc.mode` choices through libiio, `rf.freq_correction` written and its refusal outside the narrow window the bench found recorded (§7), and `rf.dc_offset_mode`/`rf.iq_tracking` printed as absent because the firmware does not carry their attributes (§6f) — reads each back `applied` or `coerced`, never `rejected`, restores the start state at the end and on failure (the fixture), prints which libiio settings the transport does not carry, and reads `info.hw_serial` and `info.fw_version` from the libiio context info; after each change one `trace` frame arrives with the right shape (its x axis exactly the window, its levels finite dBFS) |
| `APlutoSdrStatusSensorsAreRead` | basic | reads every `status.*` sensor the schema carries (the chip and board temperatures, the xadc supply sensors) and prints the values and their units; the `adm1177` pair the module's fixed list names but the device does not have prints as carrying no value (§7); read-only, nothing to restore; the same list over both transports — the sensors travel through the module, not libiio |

| Test (`PlutoTransmit`) | What it expects on the loopback |
| --- | --- |
| `ATonePresentOnlyWhileTheOutputIsOnFollowsTheGain` | no tone while off; on, the peak at the set frequency without ADC overload; a 10 dB gain step moves it 10 dB |
| `AmSidebandsStandAtTheRateAndTheDepth` | at 50 % depth, sidebands 12 dB below the carrier at ± the rate |
| `TwoTonesStandAtTheSpacing` | two equal tones, nothing between them |
| `ReceivingKeepsItsRateWhileTransmitting` | 10 s at 2.56 MS/s: the receive rate holds and no underrun is counted |
| `TheZeroSpanAtTheToneAgreesWithTheSpectrumPeak` | the zero-span median within 3 dB of the spectrum's peak |
| `TheTrackingSweepRepeatsAndStandsAboveTheOutputOff` | tracking over 500–502 MHz (RBW 10 kHz) and 485–515 MHz (RBW 30 kHz): later sweeps repeat within 1 dB at every point and stand more than 20 dB above the same sweep with the output off; the output is off after the sweep stops |
| `TheTrackingSweepLosesNoStepOverHundredsOfSweeps` | tracking over 485–515 MHz (RBW 30 kHz): of 150 sweeps at most one has a point more than 10 dB below the first |
| `ASteppedSweepShowsTheCarrierAtItsFrequency` | a carrier under a 5 MHz window swept in steps: each of three sweeps peaks within 20 kHz of it |
| `TheRssiMovesWithTheTone` | `ip:` only: `rf.rssi` changes by more than 10 |
| `TheOutputIsOffAfterClose` | reopened, the receiver sees no tone |
| `AKilledProcessLeavesNoSignal` | a child transmits and is killed; after the next open the TX gain is the lowest and no tone is seen |

Manual bench checks: `rfb devices` lists both plutosdr addresses; `rfb serve` shows the LibreSDR's trace in the web UI —
Playwright script `webui/e2e/manual/libresdr-trace.ts`. The fixed-axis plots — the LimeSDR's FM band window (96–104 MHz
at RBW 10 kHz) and the LibreSDR's 2 MHz window — are `webui/e2e/manual/sdr-windows.ts`; the LimeSDR's wide swept window
(70–1000 MHz at RBW 100 kHz) is `webui/e2e/manual/lime-wide-sweep.ts`; and the LimeSDR in max hold (the FM window 88–108
MHz at RBW 10 kHz, `trace[1].mode` max hold, set through the panel's Trace mode select) is
`webui/e2e/manual/lime-max-hold.ts`.

### 6f. libiio attribute access

The module's `writeSetting`/`readSetting` are empty (PlutoSDR_Settings.cpp:301-321) and it carries no DC/IQ tracking,
`xo_correction` or RSSI code (§6c), so those functions need libiio attribute access. The plugin reaches libiio through
**its own context**: a small wrapper (`src/iio_access.cpp`, private to the plugin) resolves the few libiio functions it
needs with `dlopen`/`dlsym` — the build machine carries no libiio development package (only the runtime
`libiio.so.0.26`, which the module already loads), so the wrapper declares the prototypes of the libiio 0.26 public API
it uses (`iio_create_context_from_uri`, `iio_context_find_device`, `iio_device_find_channel`,
`iio_device_attr_read`/`write`, `iio_channel_attr_read`/`write`, `iio_context_destroy`) and resolves them when the
context opens; a symbol that is missing, or a context that cannot be
created, makes the attributes unavailable — the parameters are absent (§4) — and never fails the open. The wrapper is
created at the open and used from the plugin's one runner thread only afterwards; the module keeps its own context and
locks.

**USB cannot carry a second context.** libiio's USB backend claims the device's IIO interface and **resets all its
pipes when a context is created** (libiio v0.26 `usb.c`: `usb_create_context` → `libusb_claim_interface` +
`usb_reset_pipes`, "Close everything"), so a second USB context to the same device closes the pipes the module's
context holds — its attribute writes and the RX stream would then fail or silently not apply. The plugin therefore
opens its libiio context only for a plutosdr address whose `uri` starts with `ip:` (the Ethernet transport, where iiod
serves several connections at once). The split is **whose context** carries the write, not SoapySDR versus libiio: the
module itself writes libiio attributes through its own context (its `setGainMode` writes `gain_control_mode`,
PlutoSDR_Settings.cpp:391-407), and those calls work on both transports. Over USB the plugin adds nothing to that —
the parameters that need the plugin's own context are **absent** from the schema, device functions the plugin cannot
reach beside the module's, not faked (§4): `rf.freq_correction`, `rf.rssi`, and the `fast_attack`/`hybrid` choices of
`agc.mode` (whose `manual`/`slow_attack` the module does carry on both transports, through its cached `getGainMode`
bool). The bench (2026-12-14) found the LibreSDR's firmware does not carry the DC/IQ tracking attributes at all, so
`rf.dc_offset_mode` and `rf.iq_tracking` are absent on it on both transports (§7). The sensors, the gain, the antenna,
the rate and the bandwidth travel through the module on both transports.

The attributes the wrapper uses, and what verifies them:

| Function | Attribute | Kind | Verified by |
| --- | --- | --- | --- |
| AGC mode | `gain_control_mode` | channel attribute, `voltage0` (input) of `ad9361-phy` | the module writes `manual`/`slow_attack` (PlutoSDR_Settings.cpp:399-403); the bench (2026-12-14): all four choices (`manual`, `slow_attack`, `fast_attack`, `hybrid`) write and read back over `ip:` |
| Frequency correction | `xo_correction` | device attribute of `ad9361-phy` | the bench (2026-12-14): present, reads 40000000; the unit is not ppm and writes outside a narrow window around the read value are refused (§7) |
| DC offset tracking | `bb_dc_offset_tracking_en`, `rf_dc_offset_tracking_en` | device attributes of `ad9361-phy` | the bench (2026-12-14): neither exists on the LibreSDR's firmware, so `rf.dc_offset_mode` is absent on it (§7) |
| IQ tracking | `quadrature_tracking_en` | device attribute of `ad9361-phy` | the bench (2026-12-14): it does not exist on the LibreSDR's firmware, so `rf.iq_tracking` is absent on it (§7) |
| RSSI | `rssi` | channel attribute, `voltage0` (input) of `ad9361-phy` | the bench (2026-12-14): `in_voltage0_rssi` of `cf-ad9361-lpc` does not exist; `rssi` of `ad9361-phy` `voltage0` does; the unit is the device's own |

**Radio state.** An AD9361 whose `ensm_mode` stands outside `fdd` (the bench unit was found in `alert`) delivers constant
data, and neither the module nor its stream calls say so or write the state back. Two programs using the unit at once,
one over `ip:` and one over `usb:`, leave it there, also after both have ended. Over `ip:` the open reads the device
attribute `ensm_mode` and, when it is not `fdd`, writes `fdd` and logs a warning. Over `usb:` the plugin cannot reach the
attribute; there, and over `ip:` when the state changes while the device is open, `status.receiver_fault` (§4) reports
the constant data, and opening the unit over `ip:` restores it.

The plugin probes the attributes at open by reading them (`iio_device_attr_read` / `iio_channel_attr_read`); an
attribute the device does not carry reads as nothing, which makes its parameter absent, so an unverified name that turns
out not to exist is not offered. The bench answers — which attributes the LibreSDR carries, the RSSI relation and the
DC-tracking effect — are in §7 (2026-12-14).

### Bench measurements

Measured on the bench unit (LibreSDR, SoapyPlutoSDR 0.2.2, libiio 0.26, SoapySDR 0.8.1) in a Release build on 2026-12-11.

- **Discovery round:** the first `plutosdr` enumeration in a process takes 1577 ms — the USB scan after the module's 500 ms
  sleep plus the network/mDNS scan; every later round in the same process returns the module's cache in 0 ms. A full
  `rfb devices` round (all plugins, fresh process) takes 2.04 s. The device list discovers 2 s after each round: the
  first round pays the scan, the later ones do not (§6a).
- **10 s of `iq` at 2 MS/s:** USB and Ethernet identical: 4929 iq frames, 20 189 184 samples in 10.01 s, 0 gaps,
  0 x-discontinuities, mean 2.02 MS/s.
- **Rate ladder (§6e), 10 s a step, first 100 ms skipped.** Asked → device reads back, measured in MS/s (MB/s of CF32),
  0 gaps at every step:
  - USB, CF32: 1→1.00 (8.0), 2→2.00 (16.0), 2.5→2.50 (20.0), 3→2.99 (23.9), 4→3.99 (31.9), 5→4.98 (39.8), 6→5.99 (47.9),
    8→7.89 (63.1) sustained; 10→7.92 (63.4) **not sustained**. Highest sustained **8 MS/s = 64 MB/s**.
  - USB, CS16: the same ladder, 8→7.87 (63.0) sustained; 10→7.91 (63.2) not sustained. Highest **8 MS/s = 64 MB/s**.
  - Ethernet, CF32: 8→7.88 (63.0) sustained; 10→7.89 (63.1) not sustained. Highest **8 MS/s = 64 MB/s**.
  - Ethernet, CS16: 8→7.85 (62.8) sustained; 10→7.89 (63.1) not sustained. Highest **8 MS/s = 64 MB/s**.
  - **Repeated on 2026-12-23** (Release, idle machine, both transports and formats alike): 6→6.00 sustained; 8→7.39–7.45, not
    sustained, 2 gaps in 10 s by the host's clock. `SoapySDRUtil --rate=8e6` gets 7.8. So the device delivers 7.4–7.9 MS/s,
    and a stream asked for 8 MS/s always loses a few percent; the 2026-12-11 test let 2 % pass. The stepped sweeps keep
    8 MS/s: each step reads a single block, which the buffers hold.
  - **CF32 and CS16 are identical on both transports** — the wire is always CS16 on this module and the format only moves
    the int16 → float conversion, which at 8 MS/s is not the host's limit — so the driver keeps `CF32` (§6d). The ~8 MS/s
    cap is the device's own (the same over USB 2.0 and over Ethernet), not the host link's.
- **`trace` at 100 MHz center, 2 MS/s, FFT 4096:** 4096 bins, axis 99–101 MHz, maximum −67.6 dBFS (USB) and −70.9 dBFS
  (Ethernet) — a live signal on the RX port.
- **Trace frames/s (`rfb serve --log-level info`, 30 s watch, the Device screen watches the trace stream only):** 28.7
  frames/s client-side at 2 MS/s — the bound of §3, the same as the LimeSDR. The server's own statistics line counts every
  frame the plugin delivers, `iq` included: 514–518 frames/s at 2 MS/s (488 blocks + ~28 traces).
- **Close during a read:** 3 ms on both transports, within 200 ms.
- **Transmit drop-outs (2026-12-24, a carrier over the loopback).** Over USB 0.6–2 MS/s lost nothing in the short runs,
  3 MS/s 0–1.35 %, 4 MS/s 12–19 %, 6 MS/s about half; over Ethernet 2 and 3 MS/s were clean, 4 MS/s 8.8 %, 6 MS/s 37 %. Over
  10 s: 2 MS/s 0.015 %, 2.5 MS/s 0–0.049 %. So the transmitting rate is capped at 2.5 MS/s (§2b) and a rare short gap
  remains.
- **Tracking over the loopback** (TX1A → 25 dB → RX1A, TX attenuation 40 dB, `gain` 50, USB, through the server, Release,
  the trace normalised to a reference stored at the start):

  | Window | Sweep time | Per-point standard deviation over 5 min (median) | Mean offset from the reference | Output on above off |
  | --- | --- | --- | --- | --- |
  | 500–502 MHz, RBW 10 kHz | 0.05 s | 0.083 dB | −0.30…+0.19 dB | 39.6 dB median, 25 dB at the worst point |
  | 485–515 MHz, RBW 10 kHz | 0.83 s | 0.020 dB | −0.14…+0.04 dB | 37.9 dB median, 31 dB at the worst point |

  A drop-out of the transmit stream takes the signal from part of a step, with no underrun counted, and the step is
  captured once more (§4). A point 10 dB or more below the first sweep's in 485–515 MHz at RBW 30 kHz, 400 sweeps a run:
  one sweep over USB and one over Ethernet, where a gap outlasted the second capture. With the host busy compiling there
  were more drop-outs.
- **Second open is busy:** with one plutosdr device open, a second open of any plutosdr address returns `Error{Code::busy}`
  naming the module's single context (§6a).

## 7. Bench answers (2026-12-14)

What each bench unit answers for the receive-control, clocking and sensor rows of §4. The hardware tests of §5 print
these answers and the run of 2026-12-14 fills the cells below — the measuring assertions (the DC-offset mode against
the centre bin, the RSSI against the FFT level) state the measure and the tolerance this table records, so a cell stays
`—` until its test has run. The LimeSDR-USB is 9070602503135 (LimeSuite 23.11, SoapySDR 0.8.1); the LibreSDR is the
AD9363 unit on USB (`usb:…`) and on Ethernet (`ip:libre.local`).

| Row | LimeSDR-USB | LibreSDR usb | LibreSDR ip |
| --- | --- | --- | --- |
| Fixed sample rate: write, read-back, span coercion | 10 MHz fixed (auto off) reads back 9 999 999.96 Hz → `coerced`; a span twice the usable band coerced to 0.4·rate/2 − guard, read back `coerced` | 4 MHz fixed reads back `applied`; the too-wide span coerced to 0.4·rate/2 − guard | as usb |
| Fixed bandwidth: write, read-back | 2 MHz `applied` | 2 MHz `applied` | 2 MHz `applied` |
| Oversampling: the ratios the chip accepts | 0, 1, 2, 4, 8, 16 accepted at a 10 MHz fixed rate; 32 `rejected` — the master clock would need 640 MHz (rate × 2 × ratio), beyond the chip's CGEN range; the plugin writes the previous ratio back, because the module would keep 32 | n/a (absent) | n/a (absent) |
| GFIR on/off: read-back | on and off both `applied` (ENABLE_GFIR_LPF / DISABLE_GFIR_LPF read back) | n/a (absent) | n/a (absent) |
| DC offset mode: the call, the read-back | the SoapySDR call (`setDCOffsetMode`); true and false both `applied` | absent (§6f) | absent — the firmware does not carry `bb_dc_offset_tracking_en` (2026-12-14) |
| Manual DC offset / IQ balance: round trip | `rf.dc_offset.re/.im` round trip `coerced` (the chip's register quantizes the value); `rf.iq_balance.re/.im` `applied` | n/a (absent) | n/a (absent) |
| AGC mode: the choices and the read-back | n/a (no gain mode) | `manual` and `slow_attack` `applied` (the module's gain mode) | all four `applied` (`manual`, `slow_attack`, `fast_attack`, `hybrid` through the libiio `gain_control_mode`) |
| Clock source / reference rate / master rate | source `internal` and `external` `applied`; `reference_rate` 40 MHz `applied`; `master_rate` reads 80 MHz at open and 640 MHz after the ratio-32 episode — the CGEN register holds the 640 MHz the rejected write requested (rate × 2 × 32) | n/a (absent) | n/a (absent) |
| `xo_correction`: present, write, read-back | n/a (absent) | absent (§6f) | present (a device attribute of `ad9361-phy`); reads 40000000; the write accepts only values in a narrow window around it (39999998–40000002 measured) and refuses the rest (`EINVAL`) — a 5 ppm-scale write is `rejected`; the unit is not ppm |
| DC/IQ tracking attributes: present | n/a | absent (§6f) | absent — the firmware does not carry `quadrature_tracking_en` (2026-12-14) |
| RSSI attribute: present, the value | n/a (absent) | absent (§6f) | present as `rssi`, a channel attribute of `ad9361-phy` `voltage0` — not `in_voltage0_rssi` of `cf-ad9361-lpc`, which does not exist; reads 82.0–83.5 (the device's own unit) |
| RSSI against the FFT level (§5 advanced) | n/a | skipped (§6f) | no fixed relation holds — `rf.rssi` 82.0–83.5 against a station at −27.5…−31.1 dBFS and a floor at −50.3…−50.5 dBFS across two runs: the offsets from the station (109.5–114.6) and from the floor (132.3–134.0) differ by ~20 dB, and the RSSI drifted up while the station's level drifted down; the RSSI's unit and scale are the device's own and uncalibrated against the frame |
| DC offset mode against the centre bin (§5) | the mode-on centre bin \|0.000149\|, the mode-off \|0.008530\| — 57×; the test asserts the mode-off bin is at least 5× the mode-on one | n/a | n/a |
| Sensors: the list, the values, the units | `clock_locked` true, `temperature` 39.7 °C (`lms7_temp`), `lo_locked` false | `board_temperature` 51.4 °C, `xadc_voltage0`–`8` (V), `temperature` 68.4 °C (`ad9361-phy` `temp0`), `ad9361_phy_voltage2` 0.017 V; `adm1177_current0` and `adm1177_voltage0` carry no value — the module's fixed sensor list names them but the device has no adm1177 | the same list and values as usb |
| `info.hw_serial`, `info.fw_version` | n/a (absent) | `hw_serial` empty, `fw_version` `v0.38-dirty` | as usb |
| libiio context over `ip:` beside the module's stream | n/a | n/a | the plugin's own libiio context reads and writes attributes beside the module's stream (`gain_control_mode`, `xo_correction`, `rssi`); the USB transport carries no second context (§6f) |
