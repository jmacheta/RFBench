# Audit Q7: Rohde & Schwarz FSH20 (FSH4/8/13/20 family)

Sources: **AF** = [doc/analyzer_features.md](../analyzer_features.md) (survey of the FSH against Siglent, Rigol, FieldFox; reused: only the function names and
section numbers are repeated here); **K40** = `FSH-K40_limpulsion.txt` (R&S FSH remote control manual, firmware 2.81+) and **OM** = `FSH_OperatingManual.txt`, both
in `~/Dokumenty/strata/v2/manuals/txt/`; **FS** = [doc/plugins/fsh.md](../plugins/fsh.md) (§4 schema, §1 `*OPT?` answer `K40,K42,K43,K15,K16` on the bench unit);
**SCH** = `plugins/fsh/src/schema.cpp`. AF §1-§10 cover the spectrum analyzer functions one by one with the manual commands; this file only classifies them against
today's schema and adds the groups AF lists only in §11 or not at all. Bench rule: no `MMEM:*`, no preset or self test (FS §2 "Never send").

Schema today (SCH, after P5p1-P5p4, Q7k and P7b; the rows marked Q7k or P7b state what the step delivers, [fsh.md](../plugins/fsh.md) §4): `mode` (choice analyzer/network_analyzer/other, writable since P7b), `sweep.start/stop/center/span/points` (631 fixed),
`rbw(.auto)`, `vbw(.auto)`, `detector` (auto peak, peak, neg peak, sample, rms), `trace[1].mode` (clear/write, max hold, min hold, average),
`trace[1].average_count`, `unit.power`, `ref_level`, `ref_level.offset`, `display.range`, `attenuation(.auto)`, `preamp`, `sweep_time(.auto)`, `continuous`,
`single_sweep`, `trigger.source/slope`, `input_impedance`, `clock.source`, `correction.transducer[1|2].state/select/unit`, `gps.receiver`, `gps.correction`,
`position.*`, `options`, `power_source`, `battery_percent`, stream `spectrum`. P7b added the network analyzer mode's schema to SCH: `sweep.start/stop/points`,
`if_bandwidth`, `s_parameters.select` (transmission S12 → channel `s12`, reflection S22 → `s22`), `generator.level`, `calibration.active` (read-only), `mode`,
`continuous`, the three readings and the stream `s_parameters`. FS §4's marker and native-measurement rows are no device functions here — markers reach the NAN
stream through the server's layer 2 (Q6/Q7m) and the native measurements stay Q9.

## Spectrum analyzer: gaps in AF §1-§10 relative to SCH

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Frequency, span, zero span, RBW, VBW, detector, trace modes, count, sweep time, points | AF §1, §3, §4, §5 | yes | none | - |
| Span full / previous / auto, center step, frequency offset | `FREQ:SPAN:FULL`, `FREQ:SPAN:AUTO`, `FREQ:CENT:STEP`, `FREQ:OFFS` (AF §1, K40) | `freq.offset`, `sweep.center_step` (Q7k) | closed by Q7k (bench 2026-12-14, FS §3 M20, M23): the offset is `shapes_data` and shifts the measurement window; the step is device state and offered. `FREQ:SPAN:FULL` is an event — no query, no state (`-113` on the bench); span auto/previous and the autoscale are UI helpers, out by the owner's decision | Q7k [x] |
| Swept / FFT / list mode, frequency scan | `FREQ:MODE`, `SWE:MODE LIST\|ESPectrum` (AF §1) | open writes `SWE`; not exposed | scan lists (spurious, SEM) | Q7l |
| Reference level offset, reference position | `DISP:TRAC:Y:RLEV:OFFS` (have), `Y:RPOS` (AF §2) | offset and `display.ref_position` (Q7k) | closed by Q7k (bench 2026-12-14, FS §3 M21): the device takes 0 although the manual says 1–10, rounds to whole numbers and refuses 11; display only — the trace data does not change with it | Q7k [x] |
| Y scale log/linear, autoscale | `DISP:TRAC:Y:SPAC`, `Y:SCAL:ADJ` (AF §2) | `display.scale` (Q7k) | closed by Q7k (bench 2026-12-14, FS §3 M22) for the scale: `TRAC:DATA?` keeps the level unit under `LIN`, so it is display only; the autoscale stays a UI helper, out by the owner's decision | Q7k [x] |
| Level unit | `UNIT:POW` (AF Units) | `unit.power` | done (P5p1) | - |
| Transducers, GPS, impedance, reference source, trigger source/slope | AF §2, §4, GPS | yes (P5p2-P5p4) + `trigger.level` (Q7k) | closed by Q7k (bench 2026-12-14, FS §3 M19): `TRIG:LEV:VID` is the shared `trigger.level` id, a percentage of the reference level (0–100), accepted in every span and acting under the zero-span `VID` source; the source `VID` itself still works only in zero span (FS §4) | Q7k [x] |
| Sweep gate, external mixing | `SWE:EGATe...` (AF §4) | none | gated sweep; the FSH20 unit has no mixer option (unverified) | later |
| Trace memory, view mode, trace math | `DISP:WIND:TRAC:MEM`, `DISP:TRAC:MODE VIEW`, `CALC:MATH` (AF §5) | none | server memory traces are planned | Q6 |
| Detector auto, averaging domain | `DET:AUTO` (AF §5) | `auto_peak` choice covers APEak only | none | - |
| Marker functions (peak, delta, N dB down, noise, counter, channel power at marker) | `CALC:MARK:*`, `CALC:DELT:*` (AF §6) | actions `frequency_counter`, `noise_marker`, `ndb_down` (Q7k) | closed for the three device results by Q7k (bench 2026-12-14, FS §3 M24–M27; device model §5 Device marker results): each action runs one sweep synchronised to its end at marker 1 and restores the marker and the function; the layer-2 noise comparison is the advanced test (measurement.md); peak search, delta markers and channel power at the marker stay layer 2 / P7b | Q5, Q7k [x] |
| Native measurements (channel power, ACLR, OBW, SEM, harmonics, spurious, TX power, AM depth) | AF §7: `CALC:MARK:FUNC:POW:*`, `POW:ACH:*`, `...:HARM`, `...:OBAN` (K40); OM §3.1 | none | the FSH can compute them on the full-resolution trace: check against layer 2 (advanced test) | Q9 |
| Limit lines | `CALC:LIM<k>:*` (AF §8, OM §3.2.8) | none | limit lines and pass/fail | Q9 |
| Display lines | `CALC<n>:DLIN` (AF §9) | none | UI | Q5 |
| Channel tables | OM §3.3 | none | stored tables: not now (owner, Q7k task, 2026-12-14) | - |
| Time/date, language, preset, state save/recall, self test | AF §10 | none by the bench rules | preset and MMEM forbidden | - |
| Screenshots, events, datasets, firmware update | OM §1.6-§1.10 | none | web UI replaces the screen; datasets via MMEM forbidden | Q11 / - |

## Network analyzer and tracking generator (K42)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Tracking generator on/off, level, attenuation, frequency | `SOUR:TG[:STAT]`, `SOUR:TG:POW`, `:FREQ`, `:ATT` (AF §10, K40) | `generator.level` in the NAN schema; the plugin sends `SOUR:TG:POW` and `SOUR:TG:AUTO ON` only (FS §2) | closed by P7b (bench 2026-12-14/15, FS §3 M28, M30, M33): the TG is a network-analyzer subsystem — the `SOUR:TG` commands answer −113 and the queries get no reply in `SAN`, `AUTO ON` turns it on and tracking in `NAN`, where the swept measurement's stimulus is its output; a TG output in spectrum mode is not offered by the instrument | P7b [x] |
| Mode switch spectrum/network analyzer | `INST NAN`, `INST SAN`; `mode` writable only to analyzer (FS §4) | `mode` writable to analyzer and network_analyzer; the write switches with the §2b polls and the busy report, and the mode carries its own schema | closed by P7b (bench 2026-12-15, FS §3 M31): the switch takes 3.7–13.3 s and the instrument answers the old mode for a short while, then is deaf until the new mode answers; the NAN schema and stream follow the mode | P7b [x] |
| Transmission and reflection, scalar and vector, formats, calibration (OSL, THRU), trace mathematics, markers, limit lines | OM §6 (6.1 calibration, 6.2 scalar, 6.3 vector, 6.4 evaluation), AF §11 | the `s_parameters` stream: `s12`/`s22` as complex magnitude+phase (`MEAS:FORM MPH`, M34), with `if_bandwidth` and `s_parameters.select` (P7b); the web UI's VNA views take the stream | closed for the stream by P7b (bench 2026-12-15, FS §3 M33–M42): the FSH's calibration is never run or written and its factory correction is real and usable as a ratio — the thru reads a median −9.93 dB over the 10 dB attenuator (M37, M38); scalar-only formats, trace mathematics, markers and limit lines stay out, markers in NAN coming from the server's layer 2 (Q6/Q7m); the server's error correction is Q8 | P7b [x], Q8 |
| Cable and antenna measurement, distance to fault | `CALC:DTF:*`, `CALC:TRAC:CABL:*`, `INP:ANT:*` (AF §11); OM §7 | none | a mode; cable model list | Q7l |

## Other modes (options on the bench unit: K40, K42, K43, K15, K16 per FS §1)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Receiver mode (K43): single frequency, frequency scan, EMI detectors, measurement time, transducers, limit lines | OM §8; AF §11 | none | an EMI-style receiver; research is Q9 | Q9 |
| Interference analyzer (K15/K16): spectrogram, C/N, C/I, maps, geographic data | OM §5; AF §11 | none | spectrogram is layer 2 (P5m); the C/N, C/I tools and maps are device functions | Q7l |
| Power meter with a power sensor, directional sensor | OM §4; `CALC:PMET:*`, `PMET:*` (AF §11) | none | needs a sensor; bench has none (unverified) | later |
| Digital modulation analyzers (GSM, WCDMA, TD-SCDMA, LTE, ...) | OM §9 | none | options not on the bench unit | - |
| Channel scanner, tune-and-listen (not FSH) | AF §11 | n/a | other vendors | - |

## Summary

Complete: the spectrum analyzer's measurement settings (frequency, bandwidths, level, trigger — source, slope and the Q7k
level, units, transducers, GPS), with Q7k the minor settings (frequency offset, center step, reference position, Y scale) and
the device's own marker results (counter, noise, N dB down as actions), and with P7b the network analyzer mode's basic
settings and its S-parameter stream (`s12`/`s22` as complex magnitude+phase) with the tracking generator's level in `NAN`
(the TG is undefined in `SAN`, FS §3 M28, M30). Partial: the network analyzer mode — no calibration is run or written
(M38), no native measurements and no markers beyond the server's layer 2. Missing: the remaining
marker functions (peak search, delta markers, channel power at the marker — layer 2), the native measurements (Q9), limit
lines, the FSH's calibration and the server's error correction (Q8), cable/antenna, receiver and interference
modes. Surprise: AF's survey is current (its "Ours today" column predates P5p1-P5p4, per its own status line), but FS §4's
P7b rows split: `generator.level` and the `s_parameters` stream are in SCH since P7b, while `generator.output` stays absent
by design — in `NAN` the stimulus is on while the sweep runs, so the mode has no separate output switch.
