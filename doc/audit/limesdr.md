# Audit Q7: LimeSDR-USB (SoapySDR / LimeSuite, plugin `soapy`, driver `lime`)

Sources: **SL** = SoapyLMS7 source in LimeSuite 23.11 (`~/Dokumenty/strata/v2/limesuite-23.11/Settings.cpp`, `Streaming.cpp`: the module the plugin loads);
**SD** = SoapySDR API (`SoapySDR/Device.hpp`: gain modes, DC offset, IQ balance, frequency correction, clock and time sources, sensors, settings, GPIO,
registers: https://github.com/pothosware/SoapySDR/wiki); **SO** = [doc/plugins/soapy.md](../plugins/soapy.md) (§2b safety, §4 schema);
**SCH** = `plugins/soapy/src/schema.cpp`; **AF** = [doc/analyzer_features.md](../analyzer_features.md). LMS7002M chip data (frequency 30 MHz-3.8 GHz) from SL
`getFrequencyRange`. The LimeSDR has no front panel; "what a panel would offer" = what LimeSuite GUI / SoapySDR expose. The plugin is a swept analyzer
(FFT in the plugin) over an IQ stream; it receives only (SO §2b).

Schema today (SO §4): `sweep.start/stop/center/span/points`, `rbw`, `detector`, `trace[1].mode`, `trace[1].average_count`, `ref_level` (dBFS, plugin
copy), `display.range`, `rf.frequency/sample_rate/bandwidth` (read-only, derived), `gain`, `gain.<element>`, `antenna`, `channel`, `trace.fft_size`,
`trace.window`, `info.*`, streams `iq` and `trace`.

## Frequency and bandwidth

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| RF tune (LO), baseband (NCO) offset | `setFrequency("RF")`, `("BB")` range +-DSP rate/2 (SL `getFrequencyRange`) | `sweep.*` windows; the LO is derived; BB not exposed | none for an analyzer (the plugin places the LO, SO §3b) | - |
| Sample rate | `setSampleRate`, oversampling setting `OVERSAMPLING` (SL `getSettingInfo`) | derived, read-only | the user cannot pick the capture rate or the oversampling; only via RBW and span | Q7f |
| Analog RX bandwidth | `setBandwidth`, `setBBLPF` (SL) | `rf.bandwidth` read-only, follows the rate (SO §4) | a user-chosen analog filter (alias suppression vs span) | Q7f |
| Digital filters | writeSetting `ENABLE_GFIR_LPF`, `DISABLE_GFIR_LPF`, per direction (SL `writeSetting`) | none | RX GFIR low-pass on/off | Q7f |
| Frequency correction (ppm) | `setFrequencyCorrection` (SD) | none; SL does not list it (unverified: not seen in SL `Settings.cpp`) | not available through SoapyLMS7; reference clock rate setting instead | Q7f |
| Spans wider than one capture | stepped sweep (SO §3b step 8) | yes | none | - |

## Amplitude (gain, path)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Overall RX gain | `setGain` (SL `listGains`: LNA, TIA, PGA, ...) | `gain` | none | - |
| Per-element gain | `LNA`, `TIA`, `PGA` (SL; TX has `PAD`, `IAMP`) | `gain.<element>` | none | - |
| Antenna / path | `listAntennas` (`GetPathNames`; LNAH, LNAL, LNAW per the bench doc) | `antenna` | none | - |
| Gain mode (AGC) | none on LMS7002M: SoapyLMS7 has no `hasGainMode` (SL list) | n/a | none | - |
| Reference level, units, attenuator | none; dBFS only | `ref_level` plugin copy | no calibrated level: a front panel with dBm would need a gain calibration per frequency and gain (a measured table), not a device feature | Q7f (calibration table: owner decides) |
| Channels | 2 RX channels (SL `getNumChannels`; plugin has `channel`) | `channel` | MIMO (both channels at once) not offered | - |

## DC offset, IQ balance, calibration

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Automatic DC offset mode | `hasDCOffsetMode`, `setDCOffsetMode` (SL lines 187-205) | none | the plugin sets `skipCal=true`, so a DC spike remains (SO §2b) | Q7f |
| Manual DC offset, IQ balance | `setDCOffset`, `setIQBalance` (SL 207-260) | none | correction of the spike and the image | Q7f |
| RX calibration | `writeSetting CALIBRATE_RX`, `CALIBRATE_TX`, `CALIBRATE` (SL `writeSetting`); the calibration uses an internal TX-RX loopback | none: `skipCal=true` always (SO §2b) | one explicit "calibrate now" action would remove the DC spike; the bench says the TX ports end in open attenuators, SO states the internal loopback emits nothing | Q7f (owner decides: SO §2b chose skipCal) |
| Test signals | `RXTSP_CONST`, `TSP_CONST`, `RXTSG_NCO`, `TXTSG_NCO` (SL settings) | none | factory/test; a built-in CW test tone at the RX would be a useful self-check; unverified | - |
| Save/load chip config | `SAVE_CONFIG`, `LOAD_CONFIG` (SL settings: file on the host) | none | files; skip | - |
| Register access | `writeRegister`, `readRegister`, `listRegisterInterfaces` (SL) | none | debug; skip | - |

## Reference, time, sensors, I/O

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Clock source | `setClockSource internal\|external`, `setReferenceClockRate` (SL 595-640) | none | external 10 MHz reference selection, the front-panel-like function an analyzer needs next to a reference | Q7f |
| Master clock | `getMasterClockRate` (SL) | none | read-only status | Q7f |
| Sensors | `lms7_temp` (deg C), `clock_locked`, `lo_locked` (SL `listSensors`; per channel `lo_locked`) | none | chip temperature and lock flags | Q7f |
| Hardware time | `hasHardwareTime`, `getHardwareTime` (SL) | none | stream timestamps for sync | later (Q10) |
| GPIO | `listGPIOBanks`, `readGPIO/writeGPIO`, direction (SL 1118-1150) | none | board GPIO: hardware-specific; skip | - |
| Info | driver, hardware, serial (empty), name | `info.*` | none (`info.serial` empty is a module property, SO §4) | - |

## Modes and transmit

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| IQ capture | `read_stream` CF32 | stream `iq` | views are Q10 | Q10 |
| Spectrum analyzer | n/a (plugin) | stream `trace` | none | - |
| Transmit: CW/modulated signal generator | TX path 2 channels, 30 MHz-3.8 GHz, `writeStream`, NCO test tone `TXTSG_NCO`, TX gain `PAD`/`IAMP` (SL) | none by rule (SO §2b: no TX call; bench: TX ports end in open attenuators) | a signal generator and a tracking generator (TX loop to RX) | Q7g (owner decides: today's rule forbids) |
| Zero span | from IQ in the plugin | not done | level vs time | Q3 |

## Summary

Complete: frequency window, gain per element, antenna, streams, spectrum views. Partial: bandwidth (derived only), calibration (disabled). Missing:
DC/IQ correction and a calibrate action, clock source, sensors (temperature, lock), GFIR switch, oversampling, TX generator (blocked by the receive-only rule),
absolute level calibration. Nothing the docs claim is missing from the schema (SO §4 lists no unimplemented rows).

## Q7f outcome (2026-12-14)

Every Q7f row above is closed here by the soapy plugin (doc/plugins/soapy.md §2a, §2b, §4, §7 — the design, fixed in
the documents; the code, the bench run and one review round are done in this step); the rows are listed below, the open
ones stated as open.

- **Sample rate, analog RX bandwidth**: `rf.sample_rate`/`rf.bandwidth` are settings with `.auto` flags (device model
  §5, soapy.md §3b step 4); the default keeps the derivation. The bench answers: soapy.md §7.
- **GFIR**: `rf.gfir` (boolean) via `writeSetting(ENABLE_GFIR_LPF/DISABLE_GFIR_LPF)`, read back from
  `readSetting(ENABLE_GFIR_LPF)`.
- **Frequency correction**: not available through SoapyLMS7 (no `setFrequencyCorrection` in its sources) — the row stays
  "none"; the reference clock rate is offered instead (`clock.reference_rate`, `clock.source`, read-only
  `clock.master_rate`).
- **DC offset mode, manual DC offset, IQ balance**: `rf.dc_offset_mode` (`setDCOffsetMode`), `rf.dc_offset.re/.im`
  (`setDCOffset`), `rf.iq_balance.re/.im` (`setIQBalance`); the advanced test measures the mode against the centre bin
  (soapy.md §5, §7).
- **RX calibration**: the `calibrate_rx` action (Lime only) writes `CALIBRATE_RX`; the streams keep `skipCal=true`.
  Whether it emits on a TX port: the SoapyLMS7 sources show only the call into the LimeSuite core (`Calibrate`), which
  is not in the extracted tree; the RX calibration runs over the chip's internal TX-to-RX loopback (soapy.md §2b), so
  nothing leaves the chip — **unverified on the bench** (the bench never runs the action; the TX ports are not cabled).
- **Reference level, units, attenuator** (absolute level): **stays open** — the calibration table is an owner decision
  the task did not make; no parameter offered.
- **Clock source, master clock**: `clock.source`, `clock.reference_rate`, `clock.master_rate` (read-only).
- **Sensors**: `status.temperature` (`lms7_temp`), `status.clock_locked`, `status.lo_locked` (channel sensor), polled
  in `acquire` (§3a).
- Not offered, as the row says: test signals, save/load config, register access, GPIO, hardware time (Q10), MIMO, TX
  (Q7g).
