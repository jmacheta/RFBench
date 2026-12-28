# Plugin `librevna`: LibreVNA over its device protocol on USB

The plugin speaks the USB device protocol of the firmware over libusb-1.0; LibreVNA-GUI takes no part. What the GUI
computes (S-parameters, dBm levels, detector, averaging, trace modes) the plugin computes the same way. Data is
uncalibrated (`uncalibrated`, `calibration.active` = `None`); calibration is the server's
([protocol](../protocol.md#calibration)). Modes: network analyzer, spectrum analyzer and generator.

Sources: the firmware at tag `v1.6.5` of github.com/jankae/LibreVNA (`Software/VNA_embedded/`) is the authority for
packet layouts; its `Device_protocol_v13.tex` is stale (protocol 13, wrong configuration bitmaps, missing
`dwell_time` and `limits_maxDwellTime`).

## 1. Identity and discovery

- USB `0x1209:0x4121`, product `VNA`, one custom interface with bulk endpoints `0x01` (host to device), `0x81` (device to
  host) and `0x82` (debug log). Linux needs a udev rule for non-root access; Windows a WinUSB driver (unverified there).
- Address: `librevna:<serial>[?record=<file>]`, serial letters and digits.
- Discovery lists each matching USB entry with a serial (no interface claimed, no port probed). The interface is claimed
  exclusively: the plugin and the GUI cannot hold it together (`busy`).

## 2. Device protocol

### Framing and checksum

| Field | Size | Content |
| --- | --- | --- |
| Header | 1 | `0x5A` |
| Length | 2 LE | whole packet |
| Type | 1 | see the table |
| Payload | length − 8 | |
| CRC | 4 LE | CRC-32/ISO-HDLC (zlib) over everything before it |

All little-endian. **`VNADatapoint` (27) carries CRC 0** (the firmware skips it); a datapoint with a nonzero field is
dropped. Decoding skips bytes before `0x5A`, rejects lengths below 8 or above the firmware's bound (plugin: 1024) and
resynchronises one byte at a time on a CRC mismatch.

### Protocol version check

The plugin implements **version 14** (firmware 1.6.5) and refuses any other with `unsupported`.

### USB transport

libusb-1.0 found through `pkg-config` (CI installs `libusb-1.0-0-dev`). Claim failure is `busy`, missing permission
`io_error` naming the udev rule, a gone device `disconnected`. Sends are blocking (1 s); waits read `0x81` in 20 ms
slices. `0x82` must be drained too: the firmware resets its TX FIFO when an IN endpoint is unread for 100 ms. A partial
packet not growing for 250 ms is dropped.

### Packets

Commands are answered with `Ack` (7) or `Nack` (10, `device_error`). The firmware drops packets when its 6 KB TX FIFO is
full, so a command or request without answer after 5 s is sent once more (all are idempotent; calibration table reads
are not). A settings packet without the standby bit starts a sweep that repeats until `SetIdle`. `DeviceStatus` arrives
on its own.

| Type | Name | Use |
| --- | --- | --- |
| 15 / 5 | `RequestDeviceInfo` / `DeviceInfo` | open: version, limits, `num_ports` |
| 26 / 25 | `RequestDeviceStatus` / `DeviceStatus` | status bits (3 source locked, 4 LO1 locked, 5 ADC overload, 6 unlevel) and three temperatures |
| 20 | `SetIdle` | stops acquisition, switches every output off |
| 11 | `Reference` | output frequency (Hz, 0 off) and input bits (auto switch, force external); RAM only |
| 2 | `SweepSettings` | 31 bytes: `f_start`, `f_stop` (8), `points` (2), `if_bandwidth` (4), power start (1/100 dBm), configuration (standby, sync master, suppress peaks, fixed power, log, sync mode bits 5–6), `stages` (3 bits count−1, then 3 bits per port), power stop, `dwell_time` (µs) |
| 27 | `VNADatapoint` | frequency (µs in zero span), power in 1/100 dBm, point number, then **three arrays**: all re, all im, all description bytes (count = (payload−12)/9; stage bits 5–7, sources P1 `0x01`, P2 `0x02`, REF `0x10`) |
| 13 / 14 | `SpectrumAnalyzerSettings` / `...Result` | settings 34 bytes: window (bits 0–1), signal ID (2), detector (3–5), DFT (6), receiver corr. (7), tracking generator (8), source corr. (9), TG port (10–11), sync (12–14), `trackingGeneratorOffset`, `trackingPower`; result: four port levels (float, 1.0 = 0 dBm), frequency, point number |
| 12 | `Generator` | frequency, level 1/100 dBm, bits 0–2 port (0 off), bit 3 amplitude correction |
| 16/17, 18/19 | `Request...Cal`, `Source/ReceiverCalPoint` | read the stored amplitude tables: `totalPoints`, `pointNum`, frequency (**LSB 10 Hz**), port 1/2 (**0.01 dB**) |
| 21 / 22 | `RequestFrequencyCorrection` / `FrequencyCorrection` | stored TCXO correction in ppm |

**Never send:** `ClearFlash` (8), `FirmwarePacket` (6), `PerformFirmwareUpdate` (9), `ManualControl` (4), and host-to-device
`SourceCalPoint` (18), `ReceiverCalPoint` (19), `FrequencyCorrection` (22). `is_never_sent(PacketType)` guards every
send. The plugin also never sends `InitiateSweep` (32), `SetTrigger`, `ClearTrigger`, status-update toggles or service
packets. `sync` bits are always 0.

## 2a. Limits

Read at open from `DeviceInfo`: 0–6 GHz, stimulus and output −40…0 dBm, IF bandwidth 6–50000 Hz, RBW 13–111500 Hz,
points to 4501, dwell to 10239 µs. The plugin clamps where the GUI does and nothing more. A hardware version other than 1
or `num_ports` other than 2 is `unsupported`.

## 2b. Open and close

**Open and close change nothing.** Open sends `RequestDeviceInfo` and `RequestDeviceStatus`, then observes for 100 ms:
datapoints or analyzer results mean a sweep left running (that mode, `sweeping` true); otherwise mode
`network_analyzer`. Label `LibreVNA <hardware> (firmware <fw>)`. Initial copies: network 1 MHz–6 GHz, 501 points, IFBW
1 kHz, stimulus −40 dBm, forward; analyzer 950–1050 MHz, RBW auto, Kaiser, peak, TG off at −20 dBm; generator 1 GHz,
−40 dBm, port 1, off. Close sends nothing (a device left sweeping or emitting continues until the next write or
acquire takes it over) and returns within 200 ms.

## 2c. Read, write, run

- The device reports no settings, so reads answer from the plugin's copies. `status.*` and `temperature.*` send
  `RequestDeviceStatus`; `calibration.*` and `frequency.correction` request their tables; `calibration.active` is `None`.
  A table with no points takes the 5 s limit and is empty; a short one is `timeout`.
- **Write order:** `mode`; `s_parameters.select`, `trace[2].enabled`; window; mode settings in schema order (`rbw` before
  `rbw.auto`); reference; `continuous`, `acquisition.limit`. Numbers are clamped as in the GUI (`coerced`); a `Nack`
  rejects its entries. The window uses the FSH's rule (`start` keeps stop, an inverted window collapses onto the written
  edge, edges rounded to 1 Hz).
- `mode` sends `SetIdle` and resets the outputs; the new settings travel with the next sweep. A `shapes_data` entry
  sends `SetIdle` if running and drops the pending cycle.
- `rbw.auto` (default on): span/100, at least 100 Hz; 10 kHz in zero span.
- `s_parameters.select`: `forward` (s11, s21, port 1 only), `reverse` (s12, s22, port 2 only, same time), `full` (all
  four, ~1.7× the time). Schema change, as is `trace[2].enabled`.
- `clock.source`/`reference.output` send one `Reference` packet; the device reports none back, the copies start at
  internal, off.
- Generator mode: each entry sends one `Generator` packet with all four values. An unconfirmed switch-on is followed by
  `SetIdle`; an unconfirmed off keeps `generator.output` on. The output stays on after close. In analyzer mode the
  tracking generator is part of the sweep settings and on only while a sweep runs.

## 2d. acquire

One frame per cycle: `SetIdle` if running, the settings packet, collect `average_count` passes, `SetIdle`, deliver. With
`continuous` false a cycle runs only when armed (`single_sweep`); `acquisition.limit` N > 0 stops after N frames. Otherwise
`acquire` just reads status for 50 ms. Every 100 ms a running sweep is
delivered as far as it has come (`swept`); not in zero span, and in a log or power sweep only after a whole one. No packet for 60 s: `SetIdle`, `timeout`.
`pause` leaves the device sweeping; `idle` sends `SetIdle`.

The firmware's standby + `InitiateSweep` flow (~0.05 s a sweep against ~5 s) is **not used**: on the bench two of three
runs stalled mid-sweep and the GUI never exercises that path. `InitiateSweep` after `SetIdle` gets an `Ack` and no sweep.

**Frames.** Analyzer: `spectrum`/`trace[1]` (and `trace[2]` = port 2), dBm, `x` in Hz. Network: `s_parameters` channels,
complex linear, `x` in Hz (`Grid`, or the device's list for a log or segmented sweep) or in dBm for a power sweep (from the reported
power). **Zero span** (start = stop): `x` is the device's µs timestamps in seconds. `uncalibrated` in the network mode and
when receiver correction is off; `overload` from the ADC status bit; `complete` false when points were lost.

## 2e. What the plugin computes (as the GUI)

- **S-parameters**: `S_ij = receiver(i, stage s_j) / reference(j, stage s_j)` from the description bytes; the reference
  value carries all port bits (`0x13` in stage 0). Forward excites port 1 (one stage), full both (two stages).
- **SA levels** `20·log10(level)` dBm; ports 1 and 2 map to `trace[1]` and `trace[2]`. No signal reads very low (−700 dBm).
- **Corrections** are applied by the firmware from stored tables, selected by bits: `apply_receiver_correction` (ARC,
  default on), `apply_source_correction` (ASC, default off), generator AC bit always set. Never written.
- **Signal ID** (default on): the device keeps the smallest level across 6–8 LO/ADC prescaler settings, removing images
  (with it off the floor sat ~9 dB higher); a sweep takes 6–8× as long.
- **DFT mode** (default on): the bit goes out only with the TG off, span ≠ 0 and RBW ≤ 3 kHz; its effect on levels is
  unmeasured.
- **Power sweep** (`sweep.type` `power`): stimulus frequency as both edges, `sweep.power_start/stop` as the excitation
  levels; frequency window and `generator.level` are inert. `sweep.fixed_power` sets the fixed-power bit only when the
  two levels are equal; `sweep.suppress_peaks` default on. `dwell_time` adds to the PLL settling; the firmware's own clamp
  runs on the previous values, so the plugin clamps.
- **Segmented sweep** (`sweep.type` `segments`): the firmware has none, so each segment is a sweep of its own, with a
  settings packet, its `average_count` passes and `SetIdle`; the points go into one frame. Window, `sweep.points`,
  `if_bandwidth`, `generator.level` and `sweep.spacing` are inert.
- **Averaging**: a network sweep is the complex mean of `average_count` passes per point, one frame per cycle. The analyzer
  sends every sweep; its trace mode `average` is the running mean of the power over `average_count` sweeps.
- **Trace mode**: max/min hold across cycles, `trace[1]` only in the analyzer, every S-parameter channel by magnitude
  (keeping phase) in the network mode.
- Status: `pll_unlocked` = source or LO1 unlocked, ignored while that PLL's temperature is 0 °C (not read yet), `level_error` = unlevel, `adc_overload`.

## 2f. Packets per open, per write and per frame

Open: 2 reads. Write: at most `SetIdle`, one `Generator`, one `Reference`; settings travel with the next sweep. Frame: the
settings packet and `SetIdle` (plus one `SetIdle` if a sweep had to be stopped). Status poll: none.

## 3. Quirks

- `max_input_level` +10 dBm on every port (user manual); the ports have no protection.
- **The device reports no settings and no mode**; another session's datapoints are dropped at the next cycle start.
- Sweeps loop until `SetIdle`; there is no "sweep finished" packet, the plugin counts points.
- **Analyzer sweep time**: `2·span/RBW` samples, ×6–8 with signal ID. At 1001 points, `rbw.auto`: 100 MHz span ~9 s
  (1.1 s without signal ID), 2 MHz ~5 s; several GHz takes minutes. The device rounds the RBW to its sample count; the
  plugin reports the requested one.
- −40 dBm is the minimum stimulus; a fresh GUI starts at −10.
- Unplugging during a sweep is `disconnected`.
- Verified against the GUI: uncalibrated S11/S21 agree to 0.03 dB, SA floors to 0.3 dB with signal ID on; a 3 dB thru is
  flat to 0.14 dB over −40…−20 dBm.

## 4. Schema

`MINF`…`MAXF` etc. are the device's limits (§2a). Groups: `bandwidth` (`dft_window`, `dft_mode`), `amplitude`
(`max_input_level`, `apply_receiver_correction`), `sweep`, `generator`, `status`, `reference`, `calibration`.

| Id | Type, unit | Range / choices | Tag |
| --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `network_analyzer`, `generator` | `device.mode` |
| `sweeping`, `firmware`, `hardware` | read only | | |
| `status.pll_unlocked`, `.level_error`, `.adc_overload`; `temperature.source`, `.lo`, `.cpu` | read only, °C | | |
| `max_input_level` | dBm, read only | 10 | `device.max_input_level` |
| `clock.source`, `reference.output` | choice | `internal external auto`; `0 10 100` MHz | |
| `frequency.correction` (ppm), `calibration.source`, `.receiver` (tables: `frequency`, `port1`, `port2`) | read only | | |
| **network analyzer** | | | |
| `sweep.start`, `.stop`, `.center`, `.span` | Hz | `MINF`…`MAXF` | `spectrum.*` |
| `sweep.points` | int | 2…4501 | `spectrum.points` |
| `if_bandwidth` | Hz | 6…50000 | `vna.if_bandwidth` |
| `trace[1].average_count`, `.mode` | int, choice | `clear_write max_hold min_hold` | `spectrum.*` |
| `generator.level` | dBm | −40…0, inert in a power sweep | `generator.level` |
| `s_parameters.select` | choice | `forward`, `reverse`, `full` | `vna.parameters` |
| `calibration.active` | text | `None` | `vna.calibration` |
| `dwell_time` | s | 0…10239 µs | |
| `sweep.spacing`, `sweep.type` | choice | `linear log`; `frequency power segments` | |
| `sweep.segments` | table | 1–32 segments, 10001 points together | `vna.segments` |
| `sweep.stimulus_frequency`, `.power_start`, `.power_stop` | Hz, dBm | defaults 1 GHz, −30, −10 | |
| `sweep.fixed_power`, `.suppress_peaks` | bool | default true | |
| `continuous`, `single_sweep`, `acquisition.limit` (0–65535, 0 unlimited) | | | `spectrum.continuous`, `.single_sweep` |
| stream `s_parameters` | `s11 s21 s12 s22` | | |
| **analyzer** | | | |
| window, `sweep.points` (default 1001; the GUI asks `span + 1` below 1001 Hz span) | | | `spectrum.*` |
| `rbw`, `rbw.auto` | Hz | 13…111500 | `spectrum.rbw` |
| `detector` | choice | `peak neg_peak normal sample average` | `spectrum.detector` |
| `dft_window` | choice | `none kaiser hann flattop` | |
| `signal_id` | bool | | `spectrum.image_rejection` |
| `dft_mode`, `apply_receiver_correction`, `apply_source_correction` | bool | | |
| `trace[1].mode`, `.average_count` (default 10), `trace[2].enabled` | | `clear_write max_hold min_hold average`; `trace[2]`: port 2, clear/write | `spectrum.*` |
| `generator.output`, `.level`, `.offset`, `.port` | tracking generator | `port1 port2` | `generator.*` |
| stream `spectrum` | `trace[1]`, `trace[2]` | dBm | |
| **generator** | | | |
| `generator.frequency`, `.level`, `.port`, `.output` | | | `generator.*` |

Not offered: `ref_level`, `display.range`, `attenuation`, `preamp`, `sweep_time`, `unit.power` (the device has none);
tracking-generator normalization is layer-2 memory math (store the reference with a through, then `math`;
[measurement](../measurement.md#trace-math)).

## 5. Safety and tests

- **Safety** ([bench rules](../development/hardware_bench.md)): the plugin limits nothing beyond the device; tests write
  stimulus and output at −20 dBm or below (the standard writes use −30) and switch outputs off in teardown, since close
  sends nothing. The LibreCAL is never opened.
- **Unit tests** `LibreVna` (`rfbench_ut_librevna`, `plugins/librevna/tests/`) run on `fake_device.hpp` (a scripted
  `PacketLink`) and replay recordings; fuzz targets cover the locator and the packet decoder.
- **Hardware tests** `LibreVnaHardware` (`rfbench_hw_librevna`); advanced ones need `librevna_thru` (port 1 → 3 dB →
  port 2).

**Open:** the compound device, multi-device sync (`syncMode`, `syncMaster`), external trigger and the four stages need two
units; the Ethernet transport of the protocol is not implemented.
