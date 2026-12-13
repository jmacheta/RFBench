# Audit Q7: tinySA (Ultra / Basic)

Sources: **WIKI** = tinySA wiki, USB interface page, the shell command list (https://tinysa.org/wiki/pmwiki.php?n=Main.USBInterface, fetched 2026-12-13);
**TS** = [doc/plugins/tinysa.md](../plugins/tinysa.md) (§2b `help` of the bench unit, §4 schema); **SCH** = `plugins/tinysa/src/schema.cpp`;
**AF** = [doc/analyzer_features.md](../analyzer_features.md). The plugin schema (SCH) holds: `mode`, `sweep.*`, `rbw(.auto)`, `attenuation(.auto)`,
`sweep_time`, `preamp`, `spur_removal`, `ref_level`, `display.range`, `enbw_ratio`, `battery`, `status`, `continuous`, `single_sweep`,
`generator.frequency/level/output`, stream `spectrum`. Everything else below is absent. A front panel is touch-only and drives the same shell
commands (WIKI), so every menu item has a command. Level of the check: command names from WIKI, behaviour "unverified" unless TS says measured.

## Frequency and span

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Start/stop/center/span, points | `sweep [start\|stop\|center\|span\|cw f]`, `sweep a b n` (WIKI) | `sweep.start/stop/center/span/points` (TS §4) | none | - |
| Zero span (CW) | `freq f`, `sweep cw f` (WIKI) | none: a span 0 window is accepted by `scanraw` (TS §3 bench 2026-12-11) but no time axis | zero span view: level vs time | Q3 |
| Span full / step / offset | menu only; `ext_gain` for level | none | span full/ half/ double is UI-side (frequency) | Q5 (UI) |
| Frequency correction | `freq_corr [ppb]`, `freq_corr pulse` (Ultra) (WIKI) | none, on never-send list (TS §2b) | stored calibration: leave out | - (policy) |
| Intermediate frequency | `if`, `if1`, `actual_freq` (WIKI, TS help list) | none | service use: leave out | - |

## Amplitude

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Reference level, scale | `trace reflevel`, `trace scale` (TS §2) | `ref_level`, `display.range` | none | - |
| Attenuation + auto | `attenuate 0..31\|auto` (WIKI) | `attenuation(.auto)` | none | - |
| LNA / preamp | `lna on\|off` (TS §3); Ultra also `lna2`, `agc` (help list) | `preamp` | `lna2`, `agc` not offered; their usage unverified | Q7a |
| External gain / level offset | `ext_gain -100..100` (WIKI) | none (TS row "later") | gain of an external preamp or attenuator | Q7a |
| Level unit | none (dBm only; AF §2) | n/a | none | - |
| Ultra spur/high-band modes | `spur on\|off`, `avoid`, `ultra on\|off`, `direct`, `lna2` (TS help list) | `spur_removal` only | `ultra`, `avoid`, `direct`: purpose and usage unverified | Q7a |
| Input selection | `mode low\|high input` (WIKI); the Basic has a high input (TS §2a: the plugin does not offer it) | low input only (TS §2b) | high input mode (range per model unverified) | Q7a |

## Bandwidth, sweep, trigger

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| RBW + auto | `rbw auto\|3..600` kHz, Ultra 0.2 kHz (WIKI, TS §2a) | `rbw(.auto)` | none | - |
| VBW | none | n/a | none | - |
| Sweep time | `sweeptime` (WIKI) | `sweep_time` | no auto flag (device has none) | - |
| Repeat per frequency | `repeat 1..1000` (WIKI) | none | averaging in the device per point: layer 2 does averaging | - |
| Trigger | `trigger auto\|normal\|single\|{level}`, Ultra `external` (WIKI) | none (TS row "later") | trigger mode and level; effect on `scanraw` unverified | Q7a |
| Run / pause / single | `pause`, `resume`, `wait`, `waitscan` (WIKI) | `continuous`, `single_sweep` by plugin copy | none (wait is never-send, TS) | - |

## Traces, detectors, memory

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Trace mode | `calc 1 off\|minh\|maxh\|maxd\|aver4\|aver16\|aver\|quasi` (Ultra `log\|lin`) (WIKI) | none; the plan names it "effect on `scanraw` output unverified" (TS §4) | device-side max/min/avg/quasi-peak; layer 2 gives max/min/avg already | Q7a (check) |
| Trace stores / subtract | `trace 1..4 ...`, `data 0..2` temp/stored/measurement (WIKI) | none (`trace` only for reflevel/scale, TS §2) | 4 stored traces | Q6 (server memory traces) |
| Detector | none selectable (quasi in `calc`) | n/a | none | - |
| Multiple traces | `trace 1..4` (WIKI) | `trace[1]` | trace 2-4 are display/stored only | Q6 |

## Markers and device measurements

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Markers | `marker {id} on\|off\|peak\|{freq}\|{index}` (WIKI) | none | layer 2 markers cover | Q5 |
| Measurements | `measure off\|harmonic\|oip3\|phase_noise\|snr\|3db_width\|occupied_width\|am\|fm\|thd\|channel_power\|linear` (Ultra adds `nf_tinysa`, `nf_store`, `nf_validate`, `nf_amp`) (WIKI) | none | the front panel's MEASURE menu: harmonics, OIP3, phase noise, SNR, -3 dB width, OBW, AM/FM depth, THD, channel power, noise figure; results are printed text (format unverified) | Q7c, Q9 |
| Channel power result | `channel [1-3]` (WIKI) | none | | Q7c |
| Level calibration table | `correction`, `leveloffset` (WIKI) | none; never-send (TS) | stored calibration: leave out | - |
| Hop (fast level at frequencies) | `hop {start} {stop} {step} [outmask]` (WIKI) | none | alternative fast scan; unneeded | - |

## Generator and calibration output

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Mode low/high output | `mode low\|high output` (WIKI) | `mode generator` = low output only (TS §4) | high output (range and level unverified) | Q7b |
| Frequency, level, on/off | `freq`, `level -76..13`, `output on\|off` (WIKI) | `generator.frequency/level/output` (P5z) | none; hardware test never switches it on (TS §3) | - |
| Level sweep delta | `levelchange -70..70` (WIKI) | none | | Q7b |
| Frequency sweep generator | `sweep start/stop` in output mode (sweeping source) (WIKI, unverified) | none | generator sweep | Q7b |
| Modulation | `modulation off\|am\|nfm\|wfm\|extern\|freq 100..6000` (Basic); Ultra `off\|am\|fm\|freq\|depth\|deviation\|burst\|period\|ontime\|count\|trigger` (WIKI) | none (TS row "later") | AM/FM/burst; output never on at the bench | Q7b |
| Calibration output | `caloutput off\|30\|15\|10\|4\|3\|2\|1` MHz (WIKI) | none; never-send (TS) because it is an RF output | front-panel menu entry; a generator-like output | Q7b (owner decides) |

## Status, system, files, presets

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Version / info / battery | `version`, `info`, `vbat` (WIKI) | device label, `battery`, `status` (run state) | none | - |
| Presets | `save 0..4`, `recall 0..4\|defaults`, `load 0..4` (WIKI) | none | device stores; `recall defaults` resets: owner decides | Q7a |
| Screen, touch | `capture`, `refresh`, `touch`, `ui` (WIKI) | none | web UI replaces the screen; no need | - |
| Self test, touch cal, reset, DFU, fwupdate, SD, usbdisk | `selftest`, `touchcal`, `reset [dfu]`, `fwupdate`, `sd_list/sd_read/sd_delete`, `usbdisk` (WIKI, TS help list) | none; mostly never-send (TS) | file access to the SD card (screen shots, traces) unverified | - (policy) |
| Display lines, colors, text | `line`, `color`, `text`, `remark` (TS help list) | none | display-only; layer 2 | Q5 |
| Limit lines | none on the device | n/a | layer 2 | Q9 |
| Spur / `deviceid`, `dac`, `vbat_offset` | stored configuration (WIKI) | none, never-send | leave out | - |

## Summary

Complete: frequency, RBW, attenuation, sweep time, reference level, scale, generator CW. Partial: modes (analyzer low input, generator low output). Missing:
trigger, `ext_gain`, device trace modes, high input and high output, the whole `measure` family, modulation, level/frequency sweep generator, presets,
`lna2/agc/ultra/avoid`. Doc surprise: none (TS §4 lists these as "later" and SCH agrees).
