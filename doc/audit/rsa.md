# Audit Q7: Tektronix RSA507A (RSA API)

Sources: **HDR** = `RSA_API.h` of the installed library (`/usr/local/include/RSA_API.h`, API 1.0.0014; the function list below is the complete exported
list of that header, grepped 2026-12-13); **PR** = Tektronix API programming reference (RSA306/306B/500A/600A: https://download.tek.com/manual/RSA300-500-600-Series-Spectrum-Analyzers-API-Programming-Reference-077103104.pdf;
its chapters on DPX, IQ block, IQ stream, trigger and tracking generator; not read in full: behaviours are "unverified" where only HDR names them);
**RS** = [doc/plugins/rsa.md](../plugins/rsa.md) (§2b the `Api` seam, §4 schema) and `SoapyRSA/doc/rsa507a.md`; **SCH** = `plugins/rsa/src/schema.cpp`.
The RSA507A has no panel at all; "panel" = Tektronix SignalVu-PC (unverified list of its measurements: not in this repo).

Schema today (RS §4, SCH): `mode` (analyzer, read-only), `sweep.start/stop/center/span/points`, `rbw`, `window`, `ref_level`, `display.range` (plugin copy),
`attenuation(.auto)`, `preamp`, `detector`, `generator.output/level` (when the tracking generator is installed), `continuous`, `single_sweep`, `info.*`,
`status.over_temperature/warmed_up/alignment_needed`, `gnss.antenna_power` (read-only at the audit), stream `spectrum` (`trace[1]`); since Q7h (2026-12-14) also `trigger.mode/source/slope/level/position`
(tag `spectrum.trigger`; gating and level verified on the bench, 2026-12-15: rsa.md §4), `vbw`, `vbw.enabled`, `unit.power`, `trace[2/3].enabled/.detector` and `generator.frequency`. Exported by HDR but not in the seam at the audit (44 members; 54 since Q7h, 71 since Q7i): see below.
Q7i (2026-12-14) added `clock.source`, `clock.reference_rate`, `gps.receiver`, `gnss.system`, `gnss.antenna_power` (rw), `gnss.freq_correction`, `gnss.time_align`, `position.*`, the `status.*` rows of the GNSS corrections, the reference time, the power status (when present), the acquisition flags and events, and the action `align`.

## Frequency, bandwidth, amplitude

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Center/start/stop/span, points (801-64001) | `CONFIG_SetCenterFreq`, `SPECTRUM_SetSettings` span, `traceLength` (HDR) | yes | none | - |
| RBW and window | `rbw`, `window` kaiser, mil_6db, blackman_harris, rectangle, flat_top, hann (HDR `SpectrumWindows`) | yes | none | - |
| VBW | `enableVBW`, `vbw` in `Spectrum_Settings` (HDR) | `vbw`, `vbw.enabled` (tag `spectrum.vbw`) | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| Reference level, attenuation, preamp | `CONFIG_*` (HDR) | yes | none | - |
| Vertical unit | `Spectrum_Settings.verticalUnit`: dBm, Watt, Volt, Amp, dBmV (HDR `SpectrumVerticalUnits`) | `unit.power` (tag `spectrum.level_unit`); `ref_level` and the frame channels follow it, the plugin converts the dBm API level at 50 Ω | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| External reference gain/level offset | none in HDR | n/a | - | - |
| Zero span | not in the spectrum call (span 0 not accepted: `minSpan`); IQ block gives it | `sweep.span` 0 and `sweep_time` (from `IQBLK_*`, rsa.md §4) | closed: bench 2026-12-15 | done 2026-12-15 |
| Sweep time | none (HDR) | `sweep_time`, plugin-side, effective in zero span | the library has none: the plugin's setting is the IQ block's length | zero span, 2026-12-15 |

## Sweep, trigger, traces

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Trigger mode, source (external, IF power level, time), transition, IF power level, position, time | `TRIG_SetTriggerMode`, `...Source`, `...Transition`, `...IFPowerTriggerLevel`, `...PositionPercent`, `...TriggerTime`, `TRIG_ForceTrigger` (HDR) | `trigger.mode`, `trigger.source`, `trigger.slope`, `trigger.level`, `trigger.position` (Q7h, tag `spectrum.trigger`; **unverified** — the RSA is not attached) | closed for the shared ids; `TRIG_SetTriggerTime` and `TRIG_ForceTrigger` are not offered (the device model's trigger set names no shared id); verified on the loopback bench 2026-12-15: the IF power trigger gates the swept `SPECTRUM_AcquireTrace` by its level (rsa.md §4), the position reads back; the slope's direction needs a modulated source and the external source a trigger signal: unverified | Q7h (done 2026-12-14), bench 2026-12-15 |
| Three traces with detectors (pos peak, neg peak, sample, average V RMS) | `SPECTRUM_SetTraceType` Trace1-3 (HDR) | `trace[1]`, `trace[2/3].enabled` and `.detector` (a schema change when the enabled set changes) | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| Trace hold/average in the device | none: `SpectrumTraces` is only Trace1-3, each with a detector (HDR) | n/a | max hold, min hold, average run in layer 2 (Q6/server), not in the device | - |
| Run/stop | `DEVICE_Run/Stop`, `SPECTRUM_Enable` | yes | none | - |
| Trace info, acquisition status | `SPECTRUM_GetTraceInfo` `acqDataStatus`: ADC overrange, ref osc unlock, low supply, data lost (RS §2b) | `status.adc_overrange`, `status.ref_osc_unlock`, `status.low_supply`, `status.data_lost`, updated by every frame and reported with `Sink::changed` (Q7i; `frame.info.acq_status` stays) | closed: Q7i (2026-12-14), hardware test `ARsaOverrangeShowsInTheStatus` passes (2026-12-15, rsa.md §2j) | Q7i (done 2026-12-14) |

## DPX, IQ, audio, IF (RSA-specific analyzers)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| DPX spectrum (persistence bitmap), DPX spectrogram | `DPX_Configure`, `DPX_SetParameters`, `DPX_GetFrameBuffer`, `DPX_GetSogramHiResLine*`, `DPX_SetSpectrumTraceType`, `DPX_SetSogramTraceType` (HDR) | none; the frame buffer, traces, spectrogram and timing are probed and recorded (rsa.md §5 "DPX", 2026-12-15) | real-time analysis: the RSA's key feature (probability of intercept, 100 percent over its realtime bandwidth: unverified numbers) | Q7j |
| IQ block capture | `IQBLK_SetIQBandwidth`, `...RecordLength`, `IQBLK_AcquireIQData`, `IQBLK_GetIQData*`, `IQBLK_GetIQAcqInfo` (HDR) | only for the zero span (rsa.md §4: bandwidth, record length, one block per sweep, 2026-12-15) | IQ views and demod from the block | Q10 |
| IQ streaming (to host or disk) | `IQSTREAM_*` incl. disk output and file info (HDR); excludes the spectrum (RS) | the client output: mode `iq`, `iq.center`, `iq.sample_rate`, `iq.bandwidth`, stream `rx` (rsa.md §4 IQ mode, bench 2026-12-15: every rate 56 MS/s / 2^N sustained, the first block of a run may be flagged) | disk output (TIQ, SIQ, MIDAS), IQ triggering, the block size; IQ views and demod | Q10 |
| IF stream | `IFSTREAM_*` (HDR) | none | rare | later |
| Audio demodulation | `AUDIO_SetMode`, `...FrequencyOffset`, `...Volume`, `AUDIO_Start`, `AUDIO_GetData` (HDR `AudioDemodMode`) | none | AM/FM listen: needs audio out in the browser | Q10 |
| Playback of recorded files | `PLAYBACK_OpenDiskFile`, `PLAYBACK_GetReplayComplete` (HDR) | none | replay recordings through the device API: not needed | - |
| Alignment | `ALIGN_RunAlignment` (never-called, RS), status read | status, and the action `align` (`prompt` "Runs the internal alignment (about 2 s); the acquisition stops while it runs.") | closed: Q7i (2026-12-14); bench: 1.88 s, clears `alignment_needed`; `ALIGN_GetWarmupStatus` reads false even after an hour on | Q7i (done 2026-12-14) |

## Reference, GNSS, time, power

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Frequency reference source | `CONFIG_SetFrequencyReferenceSource`: internal, external, GNSS, user (HDR `FREQREF_SOURCE`); `CONFIG_SetExternalRefEnable`, `...ExternalRefFrequency`, `...FreqRefUserSetting` | `clock.source` (internal, external, gnss, user) and `clock.reference_rate` (Q7i); `CONFIG_SetExternalRefEnable` is deprecated by the header and not offered; the user setting itself (`...FreqRefUserSetting`) is not offered (no header function was read for it: unverified) | closed for the source and the rate: Q7i (2026-12-14); bench: external with no reference returns 3009 and stays internal, gnss is accepted with the receiver off, user without a stored setting reads internal | Q7i (done 2026-12-14) |
| GNSS receiver | `GNSS_SetEnable`, `...SatSystem` (GPS, GLONASS, BeiDou combos), `GNSS_GetStatusRxLock`, `GNSS_Get1PPSTimestamp`, `GNSS_GetNavMessageData`, `GNSS_SetAntennaPower` (HDR) | `gps.receiver`, `gnss.system`, `gnss.antenna_power` (rw), `position.*` from the GGA sentence of `GNSS_GetNavMessageData` (Q7i); `GNSS_Get1PPSTimestamp`, `GNSS_GetStatusRxLock` and `GNSS_ClearNavMessageData` are not offered (the 1PPS event is `status.event_1pps`) | closed: Q7i (2026-12-14), the parser is unit-tested with real GGA lines and **unverified on the bench** (no antenna: no lock, no bytes, no 1PPS in 20 s) | Q7i (done 2026-12-14) |
| GNSS frequency/time corrections | `CONFIG_SetModeGnssFreqRefCorrection`, `...GnssTimeRefAlign`, `...Status...` (HDR) | `gnss.freq_correction`, `status.gnss_freq_correction`, `status.gnss_freq_quality`, `gnss.time_align`, `status.gnss_time_aligned` (Q7i) | closed: Q7i (2026-12-14); **unverified** except that the mode set returns 302 with the source internal and the receiver off | Q7i (done 2026-12-14) |
| Reference time | `REFTIME_*` (HDR) | `status.reference_time_source` (Q7i); the other `REFTIME_*` calls are not offered | closed for the source: Q7i (2026-12-14); bench: system, timestamp rate 112 MHz; the time stamps for correlating devices are not offered | Q7i (done 2026-12-14) |
| Power status, battery | `POWER_GetStatus` (HDR); RS "later" rows with 3501/3502/3601-3603 errors | `status.external_power`, `status.battery_present`, `status.battery_level`, `status.battery_charging`, `status.battery_over_temperature`, `status.battery_error`, present only when `POWER_GetStatus` succeeds at open (Q7i) | closed: Q7i (2026-12-14); the bench RSA507A answers 3502, so there the rows are absent (unit-tested with the fake only) | Q7i (done 2026-12-14) |
| Over temperature, warm-up, event status | `DEVICE_GetOverTemperatureStatus`, `ALIGN_GetWarmupStatus`, `DEVICE_GetEventStatus` | yes, and `status.event_overrange`, `status.event_trigger`, `status.event_1pps` polled after each frame (Q7i) | closed: Q7i (2026-12-14); bench: all false at idle; the overrange and trigger events measured 2026-12-15 (rsa.md §2j); 1PPS needs the antenna: unverified | Q7i (done 2026-12-14) |
| Device info | `DEVICE_GetInfo`, `GetFPGAVersion`, ... | `info.*` | none | - |
| Preset | `CONFIG_Preset` at open (RS §2d) | not exposed | stored state not changed by the user | - |

## Generator

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Tracking generator on/off, level | `TRKGEN_SetEnable`, `TRKGEN_SetOutputLevel` (HDR) | yes | the API has no generator frequency: it follows the center frequency (RS §4) | closed: read-only `generator.frequency` = the center, Q7h (2026-12-14) | Q7h (done 2026-12-14) |

## Summary

Complete: the swept spectrum with its settings and the tracking generator; the trigger parameters after Q7h (gating and level verified on the bench 2026-12-15). Reference, GNSS, time, power, flags, events and alignment are complete after Q7i (2026-12-14), the GNSS position and corrections and the power rows without measurement on the bench. Missing: DPX and spectrogram, IQ block views, IQ stream and everything built on it (Q10; the zero span uses the IQ block since 2026-12-15), audio demodulation. Surprises: (1) HDR exports 186 functions with these prefixes and the seam has 54 since Q7h (44 before); (2) RS §4 listed `reference.source`
(`CONFIG_SetFrequencyReferenceSource`) as a "later" row although `SetFrequencyReferenceSource` was already a seam member (the open never called it; Q7i made it `clock.source`); (3) the doc listed
`trace[2/3]`, `vbw`, `trigger.*`, `iq.*` as "later" rows; Q7h delivered `trigger.*`, `trace[2/3]` and `vbw`, and `iq.*` stays a later row.
