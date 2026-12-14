# Audit Q7: Tektronix RSA507A (RSA API)

Sources: **HDR** = `RSA_API.h` of the installed library (`/usr/local/include/RSA_API.h`, API 1.0.0014; the function list below is the complete exported
list of that header, grepped 2026-12-13); **PR** = Tektronix API programming reference (RSA306/306B/500A/600A: https://download.tek.com/manual/RSA300-500-600-Series-Spectrum-Analyzers-API-Programming-Reference-077103104.pdf;
its chapters on DPX, IQ block, IQ stream, trigger and tracking generator; not read in full: behaviours are "unverified" where only HDR names them);
**RS** = [doc/plugins/rsa.md](../plugins/rsa.md) (§2b the `Api` seam, §4 schema) and `SoapyRSA/doc/rsa507a.md`; **SCH** = `plugins/rsa/src/schema.cpp`.
The RSA507A has no panel at all; "panel" = Tektronix SignalVu-PC (unverified list of its measurements: not in this repo).

Schema today (RS §4, SCH): `mode` (analyzer, read-only), `sweep.start/stop/center/span/points`, `rbw`, `window`, `ref_level`, `display.range` (plugin copy),
`attenuation(.auto)`, `preamp`, `detector`, `generator.output/level` (when the tracking generator is installed), `continuous`, `single_sweep`, `info.*`,
`status.over_temperature/warmed_up/alignment_needed`, `gnss.antenna_power` (read-only), stream `spectrum` (`trace[1]`); since Q7h (2026-12-14) also `trigger.mode/source/slope/level/position`
(tag `spectrum.trigger`, **unverified** — the RSA is not attached), `vbw`, `vbw.enabled`, `unit.power`, `trace[2/3].enabled/.detector` and `generator.frequency`. Exported by HDR but not in the seam at the audit (44 members; 54 since Q7h): see below.

## Frequency, bandwidth, amplitude

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Center/start/stop/span, points (801-64001) | `CONFIG_SetCenterFreq`, `SPECTRUM_SetSettings` span, `traceLength` (HDR) | yes | none | - |
| RBW and window | `rbw`, `window` kaiser, mil_6db, blackman_harris, rectangle, flat_top, hann (HDR `SpectrumWindows`) | yes | none | - |
| VBW | `enableVBW`, `vbw` in `Spectrum_Settings` (HDR) | `vbw`, `vbw.enabled` (tag `spectrum.vbw`) | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| Reference level, attenuation, preamp | `CONFIG_*` (HDR) | yes | none | - |
| Vertical unit | `Spectrum_Settings.verticalUnit`: dBm, Watt, Volt, Amp, dBmV (HDR `SpectrumVerticalUnits`) | `unit.power` (tag `spectrum.level_unit`); `ref_level` and the frame channels follow it, the plugin converts the dBm API level at 50 Ω | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| External reference gain/level offset | none in HDR | n/a | - | - |
| Zero span | not in the spectrum call (span 0 not accepted: `minSpan`); IQ block gives it | none | level vs time | Q3 (from IQ) |
| Sweep time | none (HDR) | n/a | not offered by the API | - |

## Sweep, trigger, traces

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Trigger mode, source (external, IF power level, time), transition, IF power level, position, time | `TRIG_SetTriggerMode`, `...Source`, `...Transition`, `...IFPowerTriggerLevel`, `...PositionPercent`, `...TriggerTime`, `TRIG_ForceTrigger` (HDR) | `trigger.mode`, `trigger.source`, `trigger.slope`, `trigger.level`, `trigger.position` (Q7h, tag `spectrum.trigger`; **unverified** — the RSA is not attached) | closed for the shared ids; `TRIG_SetTriggerTime` and `TRIG_ForceTrigger` are not offered (the device model's trigger set names no shared id); whether a trigger gates the swept `SPECTRUM_AcquireTrace` stays unverified (PR) | Q7h (done 2026-12-14, unverified) |
| Three traces with detectors (pos peak, neg peak, sample, average V RMS) | `SPECTRUM_SetTraceType` Trace1-3 (HDR) | `trace[1]`, `trace[2/3].enabled` and `.detector` (a schema change when the enabled set changes) | closed: Q7h (2026-12-14) | Q7h (done 2026-12-14) |
| Trace hold/average in the device | none: `SpectrumTraces` is only Trace1-3, each with a detector (HDR) | n/a | max hold, min hold, average run in layer 2 (Q6/server), not in the device | - |
| Run/stop | `DEVICE_Run/Stop`, `SPECTRUM_Enable` | yes | none | - |
| Trace info, acquisition status | `SPECTRUM_GetTraceInfo` `acqDataStatus`: ADC overrange, ref osc unlock, low supply, data lost (RS §2b) | read internally | the flags are not shown to the user | Q7i |

## DPX, IQ, audio, IF (RSA-specific analyzers)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| DPX spectrum (persistence bitmap), DPX spectrogram | `DPX_Configure`, `DPX_SetParameters`, `DPX_GetFrameBuffer`, `DPX_GetSogramHiResLine*`, `DPX_SetSpectrumTraceType`, `DPX_SetSogramTraceType` (HDR) | none (RS "later") | real-time analysis: the RSA's key feature (probability of intercept, 100 percent over its realtime bandwidth: unverified numbers) | Q7j |
| IQ block capture | `IQBLK_SetIQBandwidth`, `...RecordLength`, `IQBLK_AcquireIQData`, `IQBLK_GetIQData*`, `IQBLK_GetIQAcqInfo` (HDR) | none | IQ views, zero span, demod | Q10 |
| IQ streaming (to host or disk) | `IQSTREAM_*` incl. disk output and file info (HDR); excludes the spectrum (RS) | none | continuous IQ (rate 56 MS/s / 2^N: RS) | Q10 |
| IF stream | `IFSTREAM_*` (HDR) | none | rare | later |
| Audio demodulation | `AUDIO_SetMode`, `...FrequencyOffset`, `...Volume`, `AUDIO_Start`, `AUDIO_GetData` (HDR `AudioDemodMode`) | none | AM/FM listen: needs audio out in the browser | Q10 |
| Playback of recorded files | `PLAYBACK_OpenDiskFile`, `PLAYBACK_GetReplayComplete` (HDR) | none | replay recordings through the device API: not needed | - |
| Alignment | `ALIGN_RunAlignment` (never-called, RS), status read | status only | run alignment is a deliberate action (takes seconds; needs warm-up): a button behind confirmation | Q7i |

## Reference, GNSS, time, power

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Frequency reference source | `CONFIG_SetFrequencyReferenceSource`: internal, external, GNSS, user (HDR `FREQREF_SOURCE`); `CONFIG_SetExternalRefEnable`, `...ExternalRefFrequency`, `...FreqRefUserSetting` | open only (RS §2b) | selectable source, external frequency, user setting | Q7i |
| GNSS receiver | `GNSS_SetEnable`, `...SatSystem` (GPS, GLONASS, BeiDou combos), `GNSS_GetStatusRxLock`, `GNSS_Get1PPSTimestamp`, `GNSS_GetNavMessageData`, `GNSS_SetAntennaPower` (HDR) | antenna power read-only | position and fix (the FSH plugin has `position.*`); NMEA message data; enabling it is receive-only | Q7i |
| GNSS frequency/time corrections | `CONFIG_SetModeGnssFreqRefCorrection`, `...GnssTimeRefAlign`, `...Status...` (HDR) | none | GPS-disciplined reference | Q7i |
| Reference time | `REFTIME_*` (HDR) | none | time stamps: needed for correlating with other devices; unverified use | Q7i |
| Power status, battery | `POWER_GetStatus` (HDR); RS "later" rows with 3501/3502/3601-3603 errors | none | battery, external power, over temperature | Q7i |
| Over temperature, warm-up, event status | `DEVICE_GetOverTemperatureStatus`, `ALIGN_GetWarmupStatus`, `DEVICE_GetEventStatus` | yes except `GetEventStatus` | trigger/overload events | Q7i |
| Device info | `DEVICE_GetInfo`, `GetFPGAVersion`, ... | `info.*` | none | - |
| Preset | `CONFIG_Preset` at open (RS §2d) | not exposed | stored state not changed by the user | - |

## Generator

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Tracking generator on/off, level | `TRKGEN_SetEnable`, `TRKGEN_SetOutputLevel` (HDR) | yes | the API has no generator frequency: it follows the center frequency (RS §4) | closed: read-only `generator.frequency` = the center, Q7h (2026-12-14) | Q7h (done 2026-12-14) |

## Summary

Complete: the swept spectrum with its settings and the tracking generator; the trigger parameters after Q7h (unverified). Partial: reference/GNSS (antenna power only), status. Missing: DPX and spectrogram, IQ block/stream and everything built on it (Q10), audio demodulation, GNSS position, reference source
selection, power/battery, alignment action. Surprises: (1) HDR exports 186 functions with these prefixes and the seam has 54 since Q7h (44 before); (2) RS §4 lists `reference.source`
(`CONFIG_SetFrequencyReferenceSource`) as a "later" row although `SetFrequencyReferenceSource` is already a seam member, called at open; (3) the doc listed
`trace[2/3]`, `vbw`, `trigger.*`, `iq.*` as "later" rows; Q7h delivered `trigger.*` (unverified), `trace[2/3]` and `vbw`, and `iq.*` stays a later row.
