# Audit Q7: tinySA (Ultra / Basic)

Sources: **WIKI** = tinySA wiki, USB interface page, the shell command list (https://tinysa.org/wiki/pmwiki.php?n=Main.USBInterface, fetched 2026-12-13);
**TS** = [doc/plugins/tinysa.md](../plugins/tinysa.md) (§2b `help` of the bench unit, §4 schema); **SCH** = `plugins/tinysa/src/schema.cpp`;
**AF** = [doc/analyzer_features.md](../analyzer_features.md). The plugin schema (SCH) holds: `mode`, `sweep.*`, `rbw(.auto)`, `attenuation(.auto)`,
`sweep_time`, `preamp`, `spur_removal`, `ref_level`, `display.range`, `enbw_ratio`, `battery`, `status`, `continuous`, `single_sweep`,
`generator.frequency/level/output`, stream `spectrum`. Everything else below was absent at the audit; the rows marked "Q7a (done
2026-12-14)" were delivered since (trigger, `ext_gain`, `lna2`, `agc`, `avoid`, `ultra`, `trace[1].mode`). A front panel is touch-only and drives the same shell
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
| LNA / preamp | `lna on\|off` (TS §3); Ultra also `lna2`, `agc` (help list) | `preamp` (P3), `lna2`, `agc` (Q7a; the device reports none of their states, TS §2) | closed; their effect on the levels measured (`lna2 0` ≈ +32 dB, `agc 7` ≈ +23 dB) | Q7a (done 2026-12-14) |
| External gain / level offset | `ext_gain -100..100` (WIKI) | `ext_gain` (Q7a; readable, and the device applies it to the measured levels) | closed | Q7a (done 2026-12-14) |
| Level unit | none (dBm only; AF §2) | n/a | none | - |
| Ultra spur/high-band modes | `spur on\|off`, `avoid`, `ultra on\|off`, `direct`, `lna2` (TS help list) | `spur_removal`, `avoid`, `ultra` (Q7a), `lna2`, `agc` (Q7a); `direct` stays | `avoid`/`ultra` offered with the firmware's ladder; their purpose is unverified (not on the wiki's command list); `ultra start` is rejected by the firmware | Q7a (done 2026-12-14, `direct` later) |
| Input selection | `mode low\|high input` (WIKI); the Basic has a high input (TS §2a: the plugin does not offer it) | low input only (TS §2b) | **not offered**: the bench Ultra rejects `mode high input` with its usage and `mode input` is the low input (bench 2026-12-14, TS §2); the Basic's high input is unverified and no Basic is on the bench | closed for the Ultra (evidence), Basic unverified |

## Bandwidth, sweep, trigger

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| RBW + auto | `rbw auto\|3..600` kHz, Ultra 0.2 kHz (WIKI, TS §2a) | `rbw(.auto)` | none | - |
| VBW | none | n/a | none | - |
| Sweep time | `sweeptime` (WIKI) | `sweep_time` | no auto flag (device has none) | - |
| Repeat per frequency | `repeat 1..1000` (WIKI) | none | averaging in the device per point: layer 2 does averaging | - |
| Trigger | `trigger auto\|normal\|single\|{level}`, Ultra `external` (WIKI) | `trigger.mode`, `trigger.level` (Q7a, tag `spectrum.trigger`) | closed, with evidence (bench 2026-12-14, TS §2): the zero-span `scanraw` waits for its trigger and `acquire` reports "waiting for trigger"; a span `scanraw` ignores the trigger; `trigger external` is rejected by this firmware (usage) — not offered | Q7a (done 2026-12-14) |
| Run / pause / single | `pause`, `resume`, `wait`, `waitscan` (WIKI) | `continuous`, `single_sweep` by plugin copy | none (wait is never-send, TS) | - |

## Traces, detectors, memory

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Trace mode | `calc 1 off\|minh\|maxh\|maxd\|aver4\|aver16\|aver\|quasi` (Ultra `log\|lin`) (WIKI) | `trace[1].mode` (Q7a, tag `spectrum.trace_mode`, the device's `calc 1`) | closed; the check the plan owed: `calc` does not change the `scanraw` output (maxh does not accumulate across scans, bench 2026-12-14) — it is the device's display/sweep engine mode; layer 2 gives max/min/avg | Q7a (done 2026-12-14) |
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
| Presets | `save 0..4`, `recall 0..4\|defaults`, `load 0..4` (WIKI) | none | not now (owner, Q7a task 2026-12-14: "Presets: not now") | - (owner) |
| Screen, touch | `capture`, `refresh`, `touch`, `ui` (WIKI) | none | web UI replaces the screen; no need | - |
| Self test, touch cal, reset, DFU, fwupdate, SD, usbdisk | `selftest`, `touchcal`, `reset [dfu]`, `fwupdate`, `sd_list/sd_read/sd_delete`, `usbdisk` (WIKI, TS help list) | none; mostly never-send (TS) | file access to the SD card (screen shots, traces) unverified | - (policy) |
| Display lines, colors, text | `line`, `color`, `text`, `remark` (TS help list) | none | display-only; layer 2 | Q5 |
| Limit lines | none on the device | n/a | layer 2 | Q9 |
| Spur / `deviceid`, `dac`, `vbat_offset` | stored configuration (WIKI) | none, never-send | leave out | - |

## Summary

Complete after Q7a (2026-12-14): frequency, RBW, attenuation, sweep time, reference level, scale, generator CW, `ext_gain`, `lna2`, `agc`, `avoid`, `ultra`, the
trigger (zero span), the device trace modes (`calc`). Partial: modes (analyzer low input, generator low output). Missing: high input (the bench firmware rejects it),
high output, the whole `measure` family, modulation, level/frequency sweep generator, presets (owner: not now), `direct`. Doc surprise: none (TS §4 lists these as
"later" and SCH agrees); the wiki's `trigger external` (Ultra) is rejected by the bench firmware.
