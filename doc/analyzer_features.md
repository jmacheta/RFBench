# Spectrum analyzer features: survey

**Status (P5t-r1).** This is the P5o survey; [plan.md](plan.md) P5p onward supersedes its **"Ours today"** column and its
proposals — what the plugins carry today is in the plugin documents and in [device model §5](device_model.md#5-semantic-tags).

Step P5o of the [plan](plan.md). The owner's request (2026-12-11): the FSH20 lacks functions that matter on an analyzer
(transducers, the units of the level axis, the GPS position, …). This document lists what spectrum analyzers offer over
remote control, grouped as on their front panels, and says for each function whether our plugins have it and whether the
[device model](device_model.md) can express it today. It ends with a proposed order of the next plugin steps (P5p and
later). No code changed.

## Sources and how to read the tables

The manuals live in `~/Dokumenty/strata/v2/manuals/` (list: `manuals/README.md`); the text files in `txt/` are what this
document cites. Citations take the form `<file>: <section or command>`; in the tables the file is an alias:

| Alias | File | What |
| --- | --- | --- |
| K40 | `FSH-K40_limpulsion.txt` | R&S FSH4/8/13/20 Remote Control via LAN or USB, software manual 1173.0089.12-28 (the edition the plan names; firmware 2.81+) |
| K40op | `FSH_OperatingManual.txt` | R&S FSH4/8/13/20 Operating Manual 1173.6275.12-23 (front-panel menus, transducers, GPS) |
| SIG | `Siglent_SSA3000XPlus_PG_E02B.txt` | Siglent SSA3000X Plus / SSA3000X-R / SVA1000X programming guide |
| RIG | `Rigol_DSA800_PG.txt` | Rigol DSA800 programming guide |
| FF | `Keysight_FieldFox_PG.txt` | Keysight FieldFox handheld analyzers programming guide (SA mode) |

The tinySA and the Tektronix RSA have no SCPI manual here: the tinySA column gives its shell commands
([doc/plugins/tinysa.md](plugins/tinysa.md): §2), the RSA column the vendor API function names
([doc/plugins/rsa.md](plugins/rsa.md): §2b). Repository facts cite the document and section, e.g.
`doc/plugins/fsh.md: §4`.

Each group is one table. One row per function. Columns:

- **Function** — the front-panel function.
- **FSH / Siglent / Rigol / FieldFox / tinySA / RSA** — the command (set form; the query form is the same with `?`), or
  `—` when the manual has no command for it. Commands are shown as the manuals print them; short forms (`FREQ:CENT`) are
  used where the manual gives them.
- **Ours today** — which of our plugins (`fsh`, `tinysa`, `rsa`, `librevna`, `soapy`, `sim`) implement the function in its schema
  today (P7a for `fsh`, P3/P3b/P5f for `tinysa`, P10a for `rsa`, P5r for `librevna`, P5i for `soapy`, P2 for `sim`).
- **Model** — whether the device model can express it now (existing tag and kind, or an untagged parameter of an existing
  type) or what is missing (a new tag, a unit-dependent value, a list parameter, a position value, a file/table).
- **Layer** — 1 (device: a parameter, action or read-only value that shapes or reports the measurement) or 2 (computed
  from frames by `measure`, [architecture](architecture.md): markers, averaging, hold, limit lines, channel power, OBW).
  "1 result" marks a device's own measurement result shown by layer 2.

**Bench check.** The optional read-only check on the bench FSH20 (V3.50, 192.168.11.117:5555) was **skipped** on
2026-12-11: an `rfb` process this session did not start was running (`pgrep -x rfb` → PID 744839), and the task rules
say to skip then. No answer below is bench-confirmed; every FSH command is cited from K40 instead. The queries that
would confirm the open points are listed in the Units, Transducers and GPS sections.

## 1. Frequency and span

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Center frequency | `FREQ:CENT` — K40: `FREQuency:CENTer` | `:SENSe:FREQuency:CENTer` — SIG | `:SENSe:FREQuency:CENTer` — RIG | `:SENSe:FREQuency:CENTer` — FF | `sweep start`+`sweep stop` (window) — tinysa.md §2 | `CONFIG_SetCenterFreq` — rsa.md §4 | fsh, tinysa, rsa, sim (`sweep.center`) | yes — tag `spectrum.center` | 1 |
| Start / stop frequency | `FREQ:STAR`, `FREQ:STOP` — K40: `FREQuency:STARt`, `FREQuency:STOP` | `:SENSe:FREQuency:STARt`, `:STOP` — SIG | `:SENSe:FREQuency:STARt`, `:STOP` — RIG | `:SENSe:FREQuency:STARt`, `:STOP` — FF | `sweep start`, `sweep stop` — tinysa.md §2b | `SPECTRUM_SetSettings` (start/stop) — rsa.md §4 | fsh, tinysa, rsa, sim (`sweep.start/stop`, window rule) | yes — tags `spectrum.start`, `spectrum.stop` | 1 |
| Span | `FREQ:SPAN` — K40: `FREQuency:SPAN` | `:SENSe:FREQuency:SPAN` — SIG | `:SENSe:FREQuency:SPAN` — RIG | `:SENSe:FREQuency:SPAN` — FF | derived from start/stop — tinysa.md §4 | `SPECTRUM_SetSettings` `span` — rsa.md §4 | fsh, tinysa, rsa, sim (`sweep.span`) | yes — tag `spectrum.span` | 1 |
| Zero span | span 0 (`FREQ:SPAN 0`) — K40: `FREQuency:SPAN` | `:SENSe:FREQuency:SPAN:ZERO` — SIG | span 0 — RIG: `FREQuency:SPAN` | `:SENSe:FREQuency:SPAN:ZERO` — FF | span 0 window — tinysa.md §2b | — | fsh, tinysa, sim, the SDRs from IQ (soapy.md §3b step 7); the definition is device model §6 | yes — span 0 is a value of `spectrum.span` | 1 |
| Span full / previous / half / double | `FREQ:SPAN:FULL` — K40: `FREQuency:SPAN:FULL` | `:FREQuency:SPAN:FULL`, `:PREVious`, `:HALF`, `:DOUBle` — SIG | `:FREQuency:SPAN:FULL`, `:PREVious`, `:ZIN`, `:ZOUT` — RIG | `:FREQuency:SPAN:FULL` — FF | — | — | none | yes — untagged action or write of `spectrum.span` | 1 |
| Span auto | `FREQ:SPAN:AUTO` — K40: `FREQuency:SPAN:AUTO` | — | — | — | — | — | none | yes — untagged boolean | 1 |
| Frequency step (tune) | `FREQ:CENT:STEP` — K40: `FREQuency:CENTer:STEP` | `:FREQuency:CENTer:STEP` — SIG | `:FREQuency:CENTer:STEP`, `:CENTer:UP`, `:DOWN` — RIG | `:FREQuency:CENTer:STEP` — FF | — | — | fsh (`sweep.center_step`, Q7k; the `:STEP:LINK` coupling stays a front-panel helper) | yes — untagged real, Hz | 1 |
| Frequency offset | `FREQ:OFFS` — K40: `FREQuency:OFFSet` | `:FREQuency:OFFSet` — SIG | `:FREQuency:OFFSet` — RIG | — | — | — | fsh (`freq.offset`, Q7k; the offset shifts the measurement window, `shapes_data`) | yes — untagged real, Hz, `shapes_data` | 1 |
| Swept vs zero-span vs FFT mode | `FREQ:MODE` — K40: `FREQuency:MODE` (the plugin writes `FREQ:MODE SWE` at open, fsh.md §2b) | `:SENSe:SWEep:MODE AUTO\|FFT\|SWEep` — SIG | — (span 0) | `:SENSe:SWEep:TYPE AUTO\|FFT\|STEP` — FF | — | — | fsh writes `FREQ:MODE SWE` at open, not exposed | yes — untagged choice | 1 |
| Monitor / frequency scan (CISPR bands, list) | list mode `SWE:MODE LIST` — K40: `SWEep:MODE`; interference analyzer K15/K16 (K40op §5) | `:SENSe:FSCan:*` (ranges, scan BW, dwell); signal list `:CALC:FSCan:MARKer:SET:SLISt` — SIG | — | `:SENSe:MEASurement:INTerference SPECtrogram\|WATerfall`, `:CHSCanner:*` — FF | — | — | none | yes — `device.mode` choice; the scan list is a table result | 1 result, 2 display |

10 functions.

## 2. Amplitude

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Reference level | `DISP:TRAC:Y:RLEV` — K40: `DISPlay:TRACe:Y:RLEVel` | `:DISP:WIND:TRAC:Y:RLEVel` — SIG | `:DISP:WIN:TRAC:Y:RLEVel` — RIG | `DISP:WIND:TRACe<n>:Y:RLEVel` — FF | `trace reflevel <dBm>` — tinysa.md §2 | `CONFIG_SetReferenceLevel` — rsa.md §4 | fsh, tinysa, rsa, sim (`ref_level`) | yes — tag `spectrum.ref_level`, but its unit is fixed dBm (see Units) | 1 |
| Reference level offset | `DISP:TRAC:Y:RLEV:OFFS` — K40: `…:RLEVel:OFFSet` | `…:RLEVel:OFFSet` — SIG | `…:RLEVel:OFFSet` — RIG | — (`:Y:BOTTom`, `:Y:TOP`) | — (`leveloffset` is calibration, never send) | — | fsh (`ref_level.offset`, untagged) | yes — untagged real, dB | 1 |
| Reference position | `DISP:TRAC:Y:RPOS` — K40: `…:RPOSition` | `:RPOSition` — SIG | `:Y:NRPosition` (noise) — RIG | `:Y:RPOSition` — FF | — | — | fsh (`display.ref_position`, Q7k; the bench rounds it to whole numbers) | yes — untagged integer | 1 |
| Display range (dB span) | `DISP:TRAC:Y` — K40: `DISPlay:TRACe:Y:SCALe` | `:Y:PDIVision` (dB/div) — SIG | `:Y:PDIVision` — RIG | `:Y:PDIVision` — FF | `trace scale <dB/div>` — tinysa.md §2 | plugin copy (no vendor call) — rsa.md §4 | fsh, tinysa, rsa, sim (`display.range`) | yes — tag `spectrum.display_range` | 1 |
| Y scale log / linear | `DISP:TRAC:Y:SPACing` — K40: `…:Y:SPACing` | `:Y:SPACing` — SIG | `:Y:SPACing` — RIG | `:SENSe:AMPLitude:SCALe LOG\|LIN` — FF | — | — | fsh (`display.scale`, Q7k; display only — `TRAC:DATA?` keeps the level unit under `LIN`, fsh.md §3) | yes — untagged choice; display only, not `shapes_data` | 1 |
| Autoscale | `DISP:TRAC:Y:ADJust` — K40: `…:Y:SCALe:ADJust` | `:Y:AUTO` — SIG | — | `:Y:AUTO` — FF | — | — | none | yes — untagged action | 1 |
| Input attenuation (+ auto) | `INP:ATT`, `INP:ATT:AUTO` — K40: `INPut:ATTenuation`, `…:AUTO` | `:SENSe:POWer:ATTenuation`, `…:AUTO` — SIG | `:SENSe:POWer:ATTenuation`, `…:AUTO` — RIG | `:SENSe:POWer:ATTenuation`, `…:AUTO` — FF | `attenuate <n>`, `attenuate auto` — tinysa.md §4 | `CONFIG_SetRFAttenuator`, `CONFIG_SetAutoAttenuationEnable` — rsa.md §4 | fsh, tinysa, rsa (`attenuation`, `attenuation.auto`) | yes — tag `spectrum.attenuation` | 1 |
| Preamp / LNA / gain | `INP:GAIN:STAT` — K40: `INPut:GAIN:STATe` | `:SENSe:POWer:GAIN[:STATe]` — SIG | `:SENSe:POWer:GAIN[:STATe]` — RIG | `:SENSe:POWer:GAIN[:STATe]`, `…:AUTO` — FF | `lna on/off` — tinysa.md §4 | `CONFIG_SetRFPreampEnable` — rsa.md §4 | fsh, tinysa, rsa (`preamp`) | yes — tag `spectrum.preamp` | 1 |
| Input impedance | `INP:IMP` (50, 75) — K40: `INPut:IMPedance` | `:SENSe:CORRection:IMPedance OHM50\|OHM75` — SIG | `:INPut:IMPedance 50\|75` — RIG | `:SENSe:CORRection:IMPedance` (NA mode) — FF | — | — | fsh reads field 19, parameter is a P7b row (fsh.md §4), not today | yes — untagged choice | 1 |
| Transducer / antenna factor | `CORR:TRAN<c>[:STATe]`, `:SELect <name>`, `:UNIT?` — K40: `CORRection:TRANsducer<c>…`; K40op §3.4 | `:SENSe:CORRection:CSET<n>:ADD/:DATA/:STATe` — SIG | `:SENSe:CORRection:CSET<n>:DATA` (1 antenna, 2 cable, 3 other, 4 user) — RIG | `:SENSe:AMPLitude:CORRections:ANTenna[:STATe]`, `MMEM:LOAD:ANTenna` — FF | `ext_gain <dB>` (scalar; the device has no transducer table) — tinysa.md §4 | — (no correction call in the seam) | fsh (`correction.transducer[1|2].state/.select/.unit`, P5p2) | yes — tag `correction.transducer`; the factor table itself stays on the device, the `.select` choices come from `MMEM:CAT?` (see Transducers) | 1 |
| Level axis unit | `UNIT:POW` (DBM\|DBUV\|DBMV\|V\|W\|DUVM\|DUAM\|V_M\|W_M2) — K40: `UNIT:POWer` | `:UNIT:POWer` (DBM\|DBMV\|DBUV\|V\|W; the parameter range adds DBUA) — SIG | `:UNIT:POWer` (DBM\|DBMV\|DBUV\|V\|W) — RIG | `:SENSe:AMPLitude:UNIT` (W, DBM, DBMV, DBUV, DBMA, DBUA, V, A, DBUVP, DBUAP, VP, DBMPMS, WPMS, MWPMS, UWPCMS, DBG, DBPT) — FF | — (dBm only) | `verticalUnit` in `Spectrum_Settings`, dBm at open — rsa.md §2d | fsh, sim (`unit.power`, P5p1; the FSH reads the unit at open) | yes — tag `spectrum.level_unit` and the Units rule (device model §5) | 1 |
| External gain | — | — | — | `:SENSe:POWer:EXTGain` (−100…+100 dB) — FF | `ext_gain <dB>` — tinysa.md §4 | — | tinysa (`ext_gain`, Q7a; the device applies it to the measured levels, tinysa.md §2) | yes — untagged real, dB, `shapes_data` | 1 |
| Antenna measurement (isotropic, K15/K16) | `INPut:ANTenna:MEASure`, `:STATe`; `CORR:TRAN<t>:ISOTropic?` — K40 | — | — | — | — | — | none | yes — untagged action + read-only boolean | 1 result |

13 functions.

## 3. Bandwidth

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Resolution bandwidth (+ auto) | `BAND`, `BAND:AUTO` — K40: `BANDwidth:RESolution`, `…:AUTO` | `:SENSe:BANDwidth:RESolution`, `…:AUTO` — SIG | `:SENSe:BANDwidth:RESolution`, `…:AUTO` — RIG | `:SENSe:BANDwidth:RESolution`, `…:AUTO` — FF | `rbw <v>`, `rbw auto` — tinysa.md §4 | `rbw` in `SPECTRUM_SetSettings` — rsa.md §4 | fsh, tinysa, sim (`rbw`, `rbw.auto`); rsa (`rbw` only — the API has no automatic RBW, rsa.md §4) | yes — tag `spectrum.rbw` | 1 |
| Video bandwidth (+ auto, ratio) | `BAND:VID`, `BAND:VID:AUTO` — K40: `BANDwidth:VIDeo`, `…:AUTO` | `:BWIDth:VIDeo`, `…:AUTO`, `…:RATio` — SIG | `:BANDwidth:VIDeo`, `…:AUTO`, `…:RATio` — RIG | `:BWIDth:VIDeo`, `…:AUTO` — FF | — | `enableVBW`, `vbw` in settings — rsa.md §4 | fsh (`vbw`, `vbw.auto`); rsa row is "later" | yes — tag `spectrum.vbw` | 1 |
| RBW filter type / window | CISPR bandwidth `BAND:CISPr`, `:AUTO` — K40 | `:SENSe:FILTer:TYPE EMI\|GAUSS` — SIG | `:SENSe:BANDwidth:EMIFilter:STATe` — RIG | FFT window `:SENSe:SPECtrum:FFT:WINDow` (IQA only) — FF | — (Gaussian, ENBW 1.065 — tinysa.md §3) | `window` (kaiser…hann) in settings — rsa.md §4 | rsa (`window`), soapy (`trace.window`) | yes — untagged choice today; a tag (`spectrum.rbw_filter`) would name it for layer 2 | 1 |
| Equivalent noise bandwidth ratio | — | — | — | — | constant 1.065 — tinysa.md §4 | — (no ENBW in the API) | tinysa, sim (`enbw_ratio`, read-only) | yes — tag `spectrum.enbw_ratio` | 1 |

4 functions.

## 4. Sweep

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Sweep time (+ auto) | `SWE:TIME`, `SWE:TIME:AUTO` — K40: `SWEep:TIME`, `…:AUTO` | `:SENSe:SWEep:TIME`, `…:AUTO` — SIG | `:SENSe:SWEep:TIME`, `…:AUTO`, `…:AUTO:RULes` — RIG | `:SENSe:SWEep:ACQuisition` 1…5000, `…:AUTO`; zero span `:SWEep:TIME` — FF | `sweeptime <s>` — tinysa.md §4 | — (no sweep time in the API) — rsa.md §4 | fsh, sim (`sweep_time`, `sweep_time.auto`); tinysa (`sweep_time` only) | yes — tag `spectrum.sweep_time` | 1 |
| Sweep count (averaged sweeps) | `SWE:COUN` — K40: `SWEep:COUNt` | `:SENSe:SWEep:COUNt` — SIG | `:SENSe:SWEep:COUNt`, `:COUNt:CURRent?` — RIG | `:SENSe:AVERage:COUNt` — FF | — (`calc 1 aver4/aver16`) | — | fsh (`trace[1].average_count`) | yes — tag `spectrum.average_count` | 1 |
| Points per trace | `SWE:POINts?` (query only, 631) — K40 | — (RT only) | `:SENSe:SWEep:POINts` — RIG | `:SENSe:SWEep:POINts` 2…10001 — FF | `scanraw <s> <e> <p>` — tinysa.md §2b | `traceLength` 801…64001 — rsa.md §4 | fsh (allowed 631), tinysa, rsa, librevna (`sweep.points`, settable in SA mode from Q7e), sim (`sweep.points`) | yes — tag `spectrum.points` | 1 |
| Continuous / single sweep | `INIT:CONT ON/OFF`; one measurement `*CLS;:INIT;*OPC` — K40: `INITiate:CONTinuous`, `INITiate:IMMediate` | `:INIT:CONTinuous`, `:INIT:IMM` — SIG | `:INIT:CONTinuous`, `:INIT:IMM`, `:PAUSe`, `:RESume` — RIG | `INIT:CONTinuous`, `INIT:IMM` — FF | `resume`, plugin copy `continuous` — tinysa.md §4 | `DEVICE_Run`/`DEVICE_Stop`, armed copy — rsa.md §2f | fsh, tinysa, rsa, librevna (`continuous`, action `single_sweep`, P5r), sim (`continuous`, action `single_sweep`) | yes — tags `spectrum.continuous`, `spectrum.single_sweep` | 1 |
| Trigger source, slope, level | `TRIG:SOUR` (IMM, EXT), `TRIG:SLOP` (POS, NEG), `TRIG:LEV:VID` — K40: `TRIGger:SEQuence:…` | `:TRIGger:SOURce IMM\|VID\|EXT`, `:RFBurst:SLOPe`, `:VIDeo:LEVel` — SIG | `:TRIGger:SEQuence:SOURce`, `:EXTernal:SLOPe`, `:VIDeo:LEVel` — RIG | `TRIGger:SOURce FREE\|EXT\|VID\|RFB…`, `:SLOPe`, `:VIDeo:LEVel`, `:DELay` — FF | `trigger auto\|normal\|single`, `trigger {level}` — tinysa.md §2 (Q7a) | `TRIG_Set/GetTriggerMode` and friends — rsa.md §4 (Q7h, unverified) | fsh (`trigger.source`, `trigger.slope`, `trigger.level` — Q7k, the level a percentage of the reference level that acts under the zero-span video trigger), tinysa (`trigger.mode`, `trigger.level`), rsa (`trigger.mode/source/slope/level/position`) | yes — tag `spectrum.trigger`, device model §5 Trigger (Q7a, Q7k) | 1 |
| Sweep gate / external mixing | `SWE:EGATe`, `:HOLDoff`, `:LENGth`, `:TIME` — K40 | — | — | FFT gate `TRIGger:FGATe:*` — FF | — | — | none | yes — untagged parameters | 1 |

6 functions.

## 5. Trace

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Trace count | 1 live trace + memory — K40 | 4 (`:TRACe[1..4]`) — SIG | 4 — RIG | 4 (`:SENSe:QUANtity:TACTive?`) — FF | 1 (`trace 1 …`) — tinysa.md §2 | 3 (Trace1…3) — rsa.md §2b | fsh, tinysa, rsa (`trace[1]`; rsa 2, 3 later), librevna (`trace[2].enabled`, Q7d), sim (`trace[2].enabled`) | yes — instances spelled out (`trace[n].…`), device_model.md §1 | 1 |
| Trace mode (write/max/min/average/view) | `DISP:TRAC:MODE` (WRITe\|MAXHold\|MINHold\|AVERage\|VIEW) — K40 | `:TRACe<n>:MODE` (+BLANk) — SIG | `:TRACe<n>:MODE` (+BLANk, VIDeoavg, POWeravg) — RIG | `:TRACe<n>:TYPE` (CLRW\|BLANk\|MAXH\|MINH\|AVG\|VIEW) — FF | `calc 1 <m>` (off, minh, maxh, maxd, aver4, aver16, aver, quasi, log, lin) — tinysa.md §4 | — (trace type carries the detector only) | fsh (4 modes, no view), sim (clear_write, max_hold, average); tinysa (`trace[1].mode` via `calc 1`, Q7a; `scanraw` unaffected, tinysa.md §2) | yes — tag `spectrum.trace_mode` with `tag_value`s | 1 |
| Trace memory / view | `DISP:WIND:TRAC:MEMory[:STATe]` — K40 | `:DISP:WIND:TRACe:MEMory` — SIG | `:MMEM:LOAD/STORe:TRACe`; TRACE2/3 carry limit data — RIG | `DISP:WIND:TRACe<n>:MEMory`, `:STORe` — FF | — | — | layer 2 (Q6): memory slots MEM1–MEM4 per client and stream, stored, shown beside the live trace, saved and loaded as files ([measurement](measurement.md#memory-traces)); no device parameter | layer 2 computes it from frames (architecture); the slots are layer-2 state, not a device parameter | 2 |
| Detector | `DET` (APEak\|NEGative\|POSitive\|SAMPle\|RMS) — K40 | `:DETector:TRACe<n>` (NEG\|POS\|SAMP\|AVER\|NORMAL\|QUASi) — SIG | `:DETector[:FUNCtion]` (NEG\|NORM\|POS\|RMS\|SAMP\|VAV\|QPEAK) — RIG | `:DETector:FUNCtion` (AUTO\|NORM\|POS\|NEG\|SAMP\|AVER) — FF | — (quasi-peak inside `calc`) | `SPECTRUM_SetTraceType` detector (PosPeak, NegPeak, Sample, AverageVRMS) — rsa.md §4 | fsh, rsa, sim (`detector`) | yes — tag `spectrum.detector` with `tag_value`s | 1 |
| Detector auto (coupled to trace mode) | `DET:AUTO` — K40 | — | — | AUTO value of `:DETector:FUNCtion` — FF | — | — | none | yes — untagged boolean, or `auto_of` | 1 |
| Averaging domain | — (AVERage mode only) | `:SENSe:AVERage:TYPE LOGPower\|POWer\|VOLTage` — SIG | `:TRACe<n>:AVERage:TYPE VIDeo\|RMS` — RIG | `:SENSe:AVERage:TYPE AUTO\|POWer\|LOG\|VOLT` — FF | — | — | sim averages in power (fixed) | yes — tag `spectrum.average_domain` | 1 |
| Trace math | `CALC:MATH<t>:DEFine`, `:STATe`, `:COPY:MEMory` — K40 | `:CALC:MATH:FUNCtion PDIF\|PSUM\|…` — SIG | `:TRACe:MATH:STATe`, `:TYPE A-B\|A+CONST\|…` — RIG | `CALC:MATH:FUNCtion NORM\|ADD\|SUB\|DIV` — FF | — | — | layer 2 (Q6): `memory_math` names a slot; data − memory in dB on real channels, data / memory on complex ones, the result replacing the displayed live trace ([measurement](measurement.md#trace-math)) | layer 2 computes it from frames (architecture); a device math parameter would be untagged | 2 |
| Trace data and format | `TRAC:DATA? TRACE1`; `FORM REAL,32`/`FORM ASC` — K40 | `:TRACe:DATA?`; `:FORMat ASCii\|REAL,32\|REAL,64` — SIG | `:TRACe:DATA? TRACE<n>`; `:FORMat ASCii\|REAL,32` — RIG | `TRACe<n>:DATA?`; `FORMat[:DATA]` — FF | `scanraw` binary uint16 — tinysa.md §2b | `SPECTRUM_GetTrace` float array — rsa.md §2f | all five deliver frames (`Frame`, `Channel`) | yes — `Frame`/`Channel` with `Axis::unit` | 1 |

8 functions.

## 6. Marker

Markers are layer 2 ([architecture](architecture.md): "Markers live in layer 2 and are not mirrored on the device; the
device's own markers stay reachable in its panel"). The device commands are listed because the panel reach and, where a
marker result is a device measurement (frequency counter, noise), the layer-2 display need them; Q7k exposes the FSH's
counter, noise and N dB down results as actions (device model §5 Device marker results, fsh.md §4), and P7b keeps the
remaining marker functions (peak search, delta markers, channel power at the marker).

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Marker state, all off | `CALC:MARK<m>[:STATe]`, `CALC:MARK:AOFF` — K40 | `:CALC:MARKer<n>:STATe`, `:MARKer:AOFF` — SIG | `:CALCulate:MARKer<n>:STATe`, `:MARKer:AOFF` — RIG | `CALC:MARKer<n>[:STATe] NORM\|DELT\|OFF`, `:MARKer:AOFF` — FF | `marker` — tinysa.md §4 | — | none | yes — untagged choice/boolean instances `marker[n].…` | 2 |
| Peak search (max, min, next, left, right) | `CALC:MARK:MAX[:PEAK]`, `:MIN[:PEAK]`, `:MAX:NEXT` — K40 | `:CALC:MARKer<n>:MAXimum`, `:MAXimum:NEXT/LEFT/RIGHt`, `:MINimize` — SIG | `:CALCulate:MARKer<n>:MAXimum:MAX/LEFT/RIGHt/NEXT`, `:MINimum` — RIG | `CALC:MARKer<n>:FUNCtion:MAXimum/MINimum/PNEXt/PLEFt/PRIGht` — FF | — | — | layer 2 (Q5): `peak`, `min`, `next_peak`, `peak_left`, `peak_right` in `measure` | layer 2 finds peaks in frames; device peaks are actions if exposed | 2 |
| Peak threshold, excursion, sort | — (fixed criteria) | `:PEAK:THReshold`, `:PEAK:EXCursion`, `:PEAK:SORT`, `:PEAK:TABLe` — SIG | `:PEAK:THReshold`, `:PEAK:EXCursion` — RIG | `:FUNCtion:PEXCursion`, `:PTHReshold`, `:TARGet` — FF | — | — | none | layer 2 parameters | 2 |
| Delta marker | `CALC:DELT<m>[:STATe]`, `:X`, `:Y?`, `:MAXimum` — K40 | `:CALC:MARKer<n>:MODE DELTa`, `:RELative:TO:MARKer` — SIG | `:CALCulate:MARKer<n>:MODE POS\|DELTA\|BAND\|SPAN`, `:DELTa:CENTer/SPAN` — RIG | `CALC:MARKer:COUPled`, `:DREF:FIXed` — FF | — | — | layer 2 (P6): a marker's `reference` | layer 2 | 2 |
| Marker frequency, amplitude | `CALC:MARK:X`, `:Y?` — K40 | `:CALC:MARKer<n>:X`, `:Y?` — SIG | `:CALCulate:MARKer<n>:X`, `:Y?` — RIG | `CALC:MARKer<n>:X`, `:Y?` — FF | `marker` — tinysa.md §4 | — | layer 2 (P6): the marker readout's x and y | layer 2 (`marker[n].frequency` in device_model.md §1 example) | 2 |
| Marker to center / to reference level | `CALC:MARK:FUNCtion:CENTer`, `:REFerence` — K40 | `[:SET]:CENTer`, `[:SET]:RLEVel` — SIG | `[:SET]:CENTer`, `[:SET]:RLEVel` — RIG | `SET:CENTer`, `SET:REFLevel` — FF | — | — | layer 2 (Q5): Marker → Center / Reference level write `spectrum.center` / `spectrum.ref_level` | layer 2 action | 2 |
| N dB down marker, N dB bandwidth | `CALC:MARK:FUNCtion:NDBDown[:STATe]`, `:RESult?` — K40 | `:FUNCtion NDB`, `:BANDwidth:NDB`, `:BANDwidth:RESult?` — SIG | `:FUNCtion NDB`, `:BANDwidth:NDB` — RIG | — | — | — | layer 2 (P6): the `ndb` marker; fsh action `ndb_down` (Q7k, the device result) | layer 2 / 1 result | 2 / 1 result |
| Noise marker | `CALC:MARK:FUNCtion:NOISe[:STATe]`, `:RESult?` — K40 | `:FUNCtion NOISe` — SIG | `:FUNCtion NOISe` — RIG | `:FUNCtion NOISe`, `:MARKer<n>:NOISe` — FF | — | — | layer 2 (Q5): the `noise` marker computes N (measurement.md); the FSH's own is the `noise_marker` action (Q7k) | layer 2 (device result when the device computes it) | 2 / 1 result |
| Frequency counter at marker | `CALC:MARK:COUNt[:STATe]`, `:COUNt:FREQuency?` — K40 | `:CALC:MARKer:FCOunt[:STATe]`, `:FCOunt:X?` — SIG | `:CALCulate:MARKer:FCOunt[:STATe]`, `:X?`, `:RESolution` — RIG | `CALC:MARKer<n>:FCOunt`, `:FCOunt:X?`, `:PRECion` — FF | — | — | fsh action `frequency_counter` (Q7k; the layer-2 interpolated peak stays the marker's x readout, measurement.md#frequency-counter) | device result: read-only parameter or action, shown by layer 2 (architecture) | 1 result |
| Channel power / OBW at marker | `CALC:MARK:FUNCtion:POWer:SELect`, `:RESult?`; `CPOWer:*` — K40 | `:CPEak[:STATe]`, `:CPSearch` — SIG | `:CPEak[:STATe]` — RIG | `:FUNCtion BPOWer`, `:FUNCtion:BAND:SPAN` — FF | — | — | none | layer 2 measurement | 2 |
| Marker table | — | `:CALC:MARKer:TABLe` — SIG | `:MARKer:TABLe:STATe` — RIG | `DISPlay:TABLe:MARKer` — FF | — | — | layer 2 / display (webui.md): the marker table under the plot | layer 2 / display | 2 |

11 functions.

## 7. Measurements

Channel power, ACLR, OBW and SEM are computable from the trace and are layer 2 ([architecture](architecture.md)); a
device's native result is a device result (read-only parameter or action) shown by layer 2. Our plugins have none of
them today; `fsh` native measurements are P7b rows (fsh.md §4).

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Native measurement select | `CALC:FEED <ResultDisplay>` — K40 | `:INSTrument:MEASure OFF\|ACPR\|CHPower\|OBW\|…` — SIG | `:CONFigure:CHPower/ACPower/OBWidth/…` — RIG | `:SENSe:MEASurement:CHANnel CHP\|OBW\|ACPR\|SEM\|NONE` — FF | — | — | none | yes — untagged choice, `device.mode`-like | 1 |
| Channel power | marker function `CALC:MARK:FUNCtion:POWer:SELect`, `:RESult?` — K40 | `:MEASure:CHPower?`, `:CHPower:DENSity?`; config `:SENSe:CHPower:BANDwidth:INTegration` — SIG | `:FETCh:CHPower?`, `:CHPower:DENSity?` — RIG | `CALC:MEASure:DATA?` (main + offsets) — FF | — | — | none | layer 2 integrates the trace; native result read-only | 2 / 1 result |
| Adjacent channel power (ACLR) | `POWer:ACHannel:*` (pairs, BW, spacing, TX channels); result `CALC:LIM<k>:ACPower:*:RESult?` — K40 | `:MEASure:ACPRatio:MAIN?/LOWer?/UPPer?`; config `:SENSe:ACPRatio:*` — SIG | `:FETCh:ACPower?/LOWer?/MAIN?/UPPer?` — RIG | `:SENSe:ACPower:OFFSet<n>:*`; `CALC:MEASure:DATA?` — FF | — | — | none | layer 2; native result read-only | 2 / 1 result |
| Occupied bandwidth | config `CALC:MARK:FUNCtion:OBAN:BANDwidth[:PCT]`; result `CALC:MARK:FUNCtion:POWer:RESult? OBANdwidth` — K40 | `:MEASure:OBWidth?`, `:CENTroid?`, `:FERRor?` — SIG | `:FETCh:OBWidth?`, `:OBWidth:FERRor?` — RIG | `:SENSe:OBW:PPOW`; `CALC:MEASure:DATA?` — FF | — | — | none | layer 2; native result read-only | 2 / 1 result |
| Spectrum emission mask (SEM) | `SWE:MODE ESPectrum`; mask `ESP:PRES[:STANdard] '<file>'`, `:SETTings ONCE`; result `CALC:MARK:FUNCtion:TXPower:RESult?` — K40 | — (mask trigger only) | — | `:SENSe:SEMask:*` (offsets, detectors, limits) — FF | — | — | none | layer 2 evaluates a mask table over the trace; the mask itself is a file/table | 2 |
| Spurious / list emission | `SWE:MODE LIST` — K40 | FSCan signal list `:CALC:SLISt:MARK:SIGNal`, `:SORT:*` — SIG | — | — | — | — | none | layer 2 list from frames; device list is a table result | 2 / 1 result |
| TX power | `CALC:MARK:FUNCtion:TXPower:RESult?` — K40 | `:MEASure:TPOWer?`; config `:SENSe:TPOWer:*` — SIG | `:FETCh:TPOWer?` — RIG | — | — | — | none | layer 2 | 2 / 1 result |
| Harmonics | `CALC:MARK:FUNCtion:HARMonics[:STATe]`, `:DISTortion?`, `:LIST?` — K40 | `:SENSe:HARMonics:*` (no result query) — SIG | `:FETCh:HARMonics[:DISTortion]?`, `:FREQuency:ALL?`, `:AMPLitude:ALL?` — RIG | — | — | — | none | layer 2 | 2 / 1 result |
| Carrier-to-noise ratio | — | `:MEASure:CNRatio?`, `:CARRier?`, `:NOISe?` — SIG | `:FETCh:CNRatio?` — RIG | — | — | — | none | layer 2 | 2 / 1 result |
| Third-order intercept (TOI) | — | `:MEASure:TOI?`, `:IP3?` — SIG | `:FETCh:TOIntercept?`, `:IP3?` — RIG | — | — | — | none | layer 2 | 2 / 1 result |
| Emission bandwidth | — | — | `:CONFigure:EBWidth`, `:FETCh:EBWidth?` — RIG | — | — | — | none | layer 2 | 2 |

11 functions.

## 8. Limit lines

Limit lines are layer 2 ([architecture](architecture.md): computed from data). The device's own limit lines are display
plus a pass/fail result: untagged parameters and a read-only value today.

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Limit line state | `CALC:LIM<k>:STATe` — K40 | `:CALC:LLINe[1\|2]:STATe` — SIG | `:CALCulate:LLINe<n>:STATe` — RIG | `CALC:LIMit[:STATe]` — FF | `line` — tinysa.md §4 | — | none | yes — untagged boolean instances | 1 |
| Limit thresholds (upper, lower) | `CALC:LIM<k>:UPPer:THReshold`, `:LOWer:THReshold`, `:UPPer/LOWer:SELect <LimitLine>` — K40 | `:CALC:LLINe<n>:TYPE UPPer\|LOWer`, `:Y`, `:DATA`, `:ADD` — SIG | `:CALCulate:LLINe<n>:DATA <x>,<ampl>{,…}` — RIG | `CALC:LIMit:LLData <segments>` — FF | — | — | none | yes — a `table` parameter holds the points; thresholds untagged reals | 1 |
| Limit check result | `CALC:LIM<k>:FAIL?` — K40 | `:CALC:LLINe:FAIL?` — SIG | `:CALCulate:LLINe:FAIL?`, `:FAIL:RATIo?` — RIG | `:STATus:QUEStionable:LIMit:CONDition?` — FF | — | — | none | yes — read-only boolean/text, polled via `changed` | 1 result |
| Limit line from file | `MMEM:LOAD` (limit files) — K40 | `:MMEM:LOAD …LIM…` — SIG | `:MMEM:LOAD:LIMit` — RIG | — (limits live in `LLData`) | — | — | none | file/table parameter; bench rules forbid `MMEM` on the FSH (fsh.md §2) | 1 |

4 functions.

## 9. Display

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Display line | `CALC<n>:DLINe`, `:DLINe:STATe` — K40 | `:DISP:WIND:TRAC:Y:DLINe(:STATe)` — SIG | `:DISP:WIN:TRAC:Y:DLINe(:STATe)` — RIG | `DISP:WIND:TRACe:Y:DLINe(:STATe)` — FF | — | — | none | yes — untagged real + boolean | 1 |
| Zoom | `DISP<n>:ZOOM:AREA[:STAT]`, `:FACTOr`, `:X`, `:Y` (Smith chart mode) — K40 | — | — | `DISP:WIND:ZOOM` (Pulse mode) — FF | — | — | none | yes — untagged parameters | 1 |
| Grid / graticule | — | `:GRATicule:GRID:BRIGhtness` — SIG | `:GRATicule:GRID` (0…10) — RIG | `DISP:GRID` (non-SA modes) — FF | — | — | none | yes — untagged real/integer | 1 |
| Trace style | `DISP:TRAC:STYLe` — K40 | — | — (hardcopy color only) | — | — | — | none | yes — untagged choice | 1 |
| Screen title / text | — | — | `:DISP:ANNotation:CLOCk` — RIG | `DISP:TITLe:DATA`, `:TITLe[:STATe]` — FF | `text`, `remark` — tinysa.md §4 | — | none | yes — untagged text | 1 |
| X scale spacing (log/linear) | — | `:DISP:WIND:TRACe:X:SPACing` — SIG | `:DISP:WIN:TRACe:X:SPACing` — RIG | — | — | — | librevna (`sweep.spacing`, Q7d — the sweep's own spacing, the frame's axis carries it) | yes — untagged choice | 1 |
| Persistence / spectrogram view | — | `:DISP:VIEW:DENSity:PERSistence` — SIG | — | `:DISP:VIEW:DENSity:*` — FF | — | — | none | waterfall/spectrogram is layer 2 from frames (P5m); a device view is a mode | 2 / 1 |

7 functions.

## 10. System

| Function | FSH | Siglent | Rigol | FieldFox | tinySA | RSA | Ours today | Model | Layer |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Position / GPS | `SYST:POS:LAT?`, `:LON?` (`LONGitude`), `:ALT?`, `:VAL?`, `GPS:CONN?`, `GPS:QUAL?`, `GPS:SAT?`; receiver `GPS[:STATe]` — K40 | — | — | `SYSTem:GPS:DATA?`, `:DATA:LAST?`, `:LSTate?`, `:CNOise?`, `:GNSS`, `[:STATe]` — FF | — | GNSS hardware on the bench unit; the seam has only antenna power — rsa.md §2b | none (rsa `gnss.antenna_power` read-only) | **missing** — a read-only position value with fix quality; see GPS | 1 |
| Time and date | `SYST:DATE`, `SYST:TIME` — K40 | `:SYSTem:DATE`, `:SYSTem:TIME` — SIG | `:SYSTem:DATE?`, `:SYSTem:TIME?` — RIG | `SYSTem:DATE?`, `:TIME?`, `:TZONe?` — FF | — | — | none | yes — untagged read-only text/real; a frame `info` value carries device time | 1 |
| Preset / factory preset | `SYST:PRESet`, `:PRESet:FACTory`, `:PRESet:USER` — K40 (never send on the bench, fsh.md §2) | `:SYSTem:PRESet`, `:PRESet:TYPE` — SIG | `:SYSTem:PRESet`, `:PRESet:TYPE` — RIG | `SYSTem:PRESet`, `:PRESet:MODE` — FF | `reset` never send — tinysa.md §2b | `CONFIG_Preset` at open — rsa.md §2d | none | yes — action; bench policy forbids it on the FSH | 1 |
| Instrument state save / recall | `MMEM:STORe:STATe 1,<file>`, `MMEM:LOAD:STATe 1,<file>` — K40 (never send) | `:MMEM:STORe/LOAD STA` — SIG | `:MMEM:STORe/LOAD:STATe` — RIG | `MMEM:STORe/LOAD:STATe` — FF | `saveconfig`, `clearconfig` never send — tinysa.md §2b | — | none | yes — action with a file argument; bench policy forbids MMEM on the FSH | 1 |
| Identity, options | `*IDN?`, `*OPT?` — K40 | `*IDN?`, `:SYSTem:OPTions?` — SIG | `*IDN?`, `:SYSTem:OPTions?`, `:VERSion?` — RIG | `*IDN?`, `*OPT?` — FF | `version`, `info` — tinysa.md §1 | `DEVICE_GetInfo` — rsa.md §2b | fsh (`options`, label), tinysa (label), rsa (`info.*`), soapy (`info.*`), sim (discovery label) | yes — text parameters and `Schema::device_label` | 1 |
| Battery / power source | `SYST:POW:SOUR?`, `SYST:POW:STAT?` — K40 | — | — | — | `vbat` — tinysa.md §4 | `POWER_GetStatus` (later row) — rsa.md §4 | fsh (`power_source`, `battery_percent`), tinysa (`battery`) | yes — untagged read-only | 1 |
| Self test, alignment, calibration | `CALibration:STATus?`, `:MODE?` (read-only) — K40 | — | `*TST?`, `:CALibration:AUTO` — RIG | `:SENSe:ALIGnment:*[:STATe]`, `:NOW` — FF | `selftest` never send — tinysa.md §2b | `ALIGN_GetWarmupStatus`, `ALIGN_GetAlignmentNeeded` (never `RunAlignment`) — rsa.md §2b | rsa (`status.*`) | yes — untagged read-only boolean | 1 |
| Frequency reference source | `ROSC:SOUR?` (INT, EXT) — K40 (field 20 of the settings query) | — | `:SENSe:EXTRef:STATe?` (query only) — RIG | `:SENSe:ROSCillator:SOURce INT\|EXT\|GPS`, `:STATus?` — FF | — | `CONFIG_SetFrequencyReferenceSource` (open only) — rsa.md §2b | soapy (`clock.source`, LimeSDR, Q7f), fsh (`clock.source`, P5p4), librevna (`clock.source`, `reference.output`, Q7d — device model §5 Reference fixes the id) | yes — untagged choice | 1 |
| Language | `SYST:LANG?`, `:LANG:CATalog?` — K40 | `:SYSTem:LANGuage` — SIG | `:SYSTem:LANGuage` — RIG | no language-select command; `:SYSTem:PREFerences:DFLT` resets language and display preferences — FF | — | — | none | yes — untagged choice | 1 |
| Key lock / remote lockout | — | — | `:SYSTem:KLOCk` — RIG | `:INSTrument:RLOCkout:DISable` — FF | — | — | none | yes — untagged boolean | 1 |
| Output / tracking generator | `SOUR:TG:POW`, `SOUR:TG[:STATe]`, `:FREQuency`, `:ATTenuation` — K40 (P7b rows) | `:OUTPut[:STATe]` ("Sets TG on or off") — SIG | `:OUTPut[:STATe]`, `:SOURce:POWer:LEVel:IMM:AMPLitude` — RIG | `SOURce:ENABle`, `SOURce:POWer`, `SOURce:FREQuency`, `:MODE` — FF | `output`, `level`, `freq` never on at the bench — tinysa.md §2b | `TRKGEN_SetEnable/OutputLevel` — rsa.md §4 | rsa, sim (`generator.output`, `generator.level`) | yes — tags `generator.output`, `generator.level`, `generator.frequency` | 1 |

11 functions.

## 11. Groups the manuals have that the list above misses

- **R&S FSH modes and options** (K40op §5–§8, K40): receiver mode (K43, K40op §8), vector or network analyzer mode
  (K42, K40op §6.3; the `NAN` mode of fsh.md §2b), interference analyzer (K15/K16 — installed on the bench unit,
  `*OPT?` answers `K40,K42,K43,K15,K16`, fsh.md §1), power meter mode (`CALC:PMETer:*`, `[SENSe:]PMETer:*`),
  distance-to-fault (K41, K40op §7; `CALC:DTF:*`, `CALC:TRANsform:*`), cable and antenna measurement (`CALC:TRACe:CABLe:*`,
  `INPut:ANTenna:*`), calibration (`CALibration:*`), trace mathematics (`CALC:MATH:*`). The device model expresses a mode
  with the `device.mode` choice; each mode is its own schema (device_model.md §3).
- **Siglent**: FSCan CISPR monitor with quasi-peak/average/peak detectors and a signal list (SIG `:SENSe:FSCan:*`,
  `:CALC:FSCan:*`), real-time spectrogram and density views (`:DISP:VIEW:SPECtrogram`, `:DISP:VIEW:DENSity`), VNA and DTF
  on the SVA1000X (`:INSTrument SA|MA|DTF|VNA`), AM/FM demod with audio (`:SENSe:DEMod:*`).
- **Rigol**: SIGCapture — real-time trace capture, max hold and 2FSK capture with mark thresholds
  (RIG `:SENSe:SIGCapture:*`) — a capture mode, not a sweep; AM/FM demod (`:SENSe:DEMod:*`); VSWR measurement
  (`:SENSe:VSWR:STATe`, `:CALCulate:MARKer<n>:VSValue?`); hardcopy (`:HCOPy:*`).
- **FieldFox**: IQ streaming (`:SENSe:IQSTream:*`), record/playback sessions (`:RECPlayback:*`), data logging
  (`:DLOGging:*`), channel scanner (`:CHSCanner:*`), map and GPS display (`:SYSTem:MAP:*`), tune-and-listen and audio
  capture (`:SENSe:TAListen:*`, `:SENSe:AUDio:CAPTure:*`).
- **Model note**: capture and streaming need the `iq` stream kind, which exists (device_model.md §6.3); a list or table
  result needs the `table` type, which exists (§2). Nothing here forces a model change; the steps that need them add tags.

## Units

How a level-unit change (dBm, dBµV, dBmV, W, V, dBµV/m with a transducer) affects the model, and the rule proposed.

What the devices do today:

- The FSH has `UNIT:POW <Unit>` with `DBM | DBUV | DBMV | V | W | DUVM | DUAM | V_M | W_M2` (K40: `UNIT:POWer`); the unit
  follows the mode and, with a transducer, the transducer's unit: a dBµV/m transducer puts the axis and the marker in
  dBµV/m, and V/m becomes selectable; a dBµA/m transducer fixes the display to dBµA/m (K40op §3.4.1). The reference level
  is written and read in that unit (K40: `DISPlay:TRACe:Y:RLEVel`), and `TRAC:DATA?` returns levels in it.
- Siglent `:UNIT:POWer` (DBM|DBMV|DBUV|V|W; the parameter range adds DBUA) and Rigol `:UNIT:POWer`
  (DBM|DBMV|DBUV|V|W) behave the same (SIG, RIG). FieldFox `:SENSe:AMPLitude:UNIT` has the long list and states that it affects reference level, trigger
  level, limit lines, marker annotation, channel power and `TRACe:DATA?` (FF).
- The tinySA has no unit command (dBm only); the RSA's `Spectrum_Settings` carries `verticalUnit`, which the plugin sets
  to dBm at open (rsa.md §2d step 10) and never changes.

What the model says today: the tag `spectrum.ref_level` is "real, dBm" (device_model.md §5) and `Channel::unit` is a
free string (§6). A device in dBµV therefore cannot be described faithfully: writing dBµV into a parameter tagged
`dBm` would lie to layer 2, which adds levels and thresholds in the unit of the tag.

**Proposed rule** (for P5p; the owner decides):

1. One choice parameter `unit.power` per device that has a unit command, tagged with a new tag `spectrum.level_unit`;
   its `tag_value`s are the unit symbols the device supports (`dBm`, `dBµV`, `dBmV`, `V`, `W`, …). `shapes_data`: the
   unit changes what a frame's numbers mean. A device without the command (tinySA, RSA) has no parameter; layer 2 must
   not assume dBm but read the unit from the frame.
2. `spectrum.ref_level` keeps its tag; the plugin sets the parameter's `unit` string to the selected unit, and a unit
   change is a schema change (`schema_changed`, device_model.md §7) so the panel and the codec follow.
3. Frames: `Channel::unit` and the y axis carry the selected unit; with an active field-strength transducer they carry
   the transducer's unit (K40op §3.4.1). `provenance` carries `unit.power` and the transducer state (both `shapes_data`).
4. Differences stay in dB and are untouched: `spectrum.display_range`, `ref_level.offset`, attenuation, ENBW ratio.
   Limit thresholds in dB stay dB; a limit line given in a field unit is a table the layer evaluates in the frame unit.
5. Rejected alternative: converting every level to dBm inside the plugin. It loses the field-strength meaning the
   transducer already applied, and the plugin would need the antenna factor the device holds; passing the device's unit
   through is faithful and needs no correction math in layer 1.

## Transducers

What the FSH stores and how it is reached remotely:

- A transducer factor is a frequency/level pair list (up to 1000 reference values) with a unit
  (`dB | dBµV/m | dBµA/m | W/m²`); the FSH interpolates with a modified spline and applies it to the trace, shifting the
  reference level by the maximum factor (K40op §3.4, §3.4.2). Two transducers run at once: the primary with any unit,
  the secondary with `dB`, added into a total transducer (K40op §3.4). Outside the defined range the factor is zero
  (K40op §3.4.3). Factors are created and edited with the FSH4View package and transferred into the internal memory;
  datasets store the active factors and recall switches them on (K40op §3.4.4, §8.2.5).
- Remote commands: `[SENSe:]CORRection:TRANsducer<c>[:STATe] <State>`, `:SELect <TransducerFactor>` (a name; the device
  creates the factor when the name does not exist), `:UNIT?`; the isotropic antenna factor is
  `:CORRection:TRANsducer<t>:ISOTropic[:STATe]?` (K40, spectrum analyzer chapter; the antenna chapter repeats it).
- **Listing the names needs a file query.** The only documented way to list what is stored is `MMEMory:CATalog?`
  (K40, MMEMory chapter). The bench rules forbid `MMEM:*` on the FSH (fsh.md §2, "Never send"). The owner's choice is
  between: (a) no listing — `select` is a free-text parameter, the state a boolean, `unit` read-only, and the user types
  the name the FSH4View package gave it; (b) a single read-only `MMEMory:CATalog?` query restricted to the transducer
  directory as a documented exception; (c) the plugin keeps its own list of names in its data directory, not on the
  device. This document proposes (a) and leaves (b) and (c) to the owner.
- What the model needs: nothing new. `correction.transducer[1].state` (boolean), `correction.transducer[1].select`
  (text, arbitrary name), `correction.transducer[1].unit` (read-only text), and the same for `[2]`; all `shapes_data`
  (they move every level and the frame unit). A factor table would fit the `table` type (device_model.md §2) but the FSH
  reports no factor over a documented query, so a table stays empty on this device. Siglent and Rigol do report their
  correction points (`:CORRection:CSET<n>:DATA?`, RIG/SIG), so their plugins can fill a table parameter; FieldFox loads
  antenna factors from files (`MMEM:LOAD:ANTenna`, FF) which the bench rules do not forbid there but which are outside
  this step.
- Bench confirmation left open: `CORR:TRAN1?`, `CORR:TRAN1:SEL?`, `CORR:TRAN1:UNIT?` (the bench check was skipped, see
  the introduction).

## GPS / position

- **FSH**: read-only queries `SYSTem:POSition:LATitude?`, `:LONGitude?`, `:ALTitude?`, `:VALid?`,
  `:GPS:CONNected?`, `:GPS:QUALity?`, `:GPS:SATellites?`; the receiver itself is switched with
  `:GPS[:STATe] ON|OFF` (K40, SYSTem chapter, position section). Reading the position changes no instrument state — the
  queries only read; switching the receiver on is a state change but receive-only, nothing transmits. The open sequence
  of the plugin (fsh.md §2b) does not touch it, so the receiver stays as the next open found it.
- **FieldFox**: `SYSTem:GPS:DATA?` returns latitude, longitude, elevation and a UTC timestamp; `:GPS:DATA:LAST?` adds
  the seconds since the last fix; `:GPS:LSTate?` the lock state (0 off, 1 locked, 2 on unlocked, 3 no device);
  `:GPS:CNOise?` the per-satellite C/N; `:GPS:GNSS` the constellation; `:GPS[:STATe] OFF|EXTernal|INTernal`
  (FF, System chapter). Again read-only queries do not change state.
- **What the model needs**: a read-only position value with fix quality. No new type is required: scalar parameters
  under a `position` group — `position.latitude` (real, °), `position.longitude` (real, °), `position.altitude`
  (real, m), `position.fix` (choice: `none`, `fix2d`, `fix3d`, `dgps`), `position.satellites` (integer) — polled like
  the battery and reported with `Sink::changed` while watched (device_model.md §4.3). A tag is optional: layer 2 needs
  no position today, so untagged ids suffice; if a tag is wanted it should be one new tag `device.position` on
  `position.fix` only. A single `table` or text value would pack the five into one parameter but makes polling and
  display coarser; the scalars are proposed.
- The RSA has GNSS hardware on the bench unit but its seam (`GNSS_*`: antenna power only, rsa.md §2b) reports no
  position; a later step adds the Api members if the header offers them.

## Proposed next steps

Ordered; the owner decides. FSH first, as the task names. Each step ends with its bench check (read-only queries where
the rule allows) and its unit/hardware tests.

1. **P5p-1 — FSH level unit.** Expose `UNIT:POW` as the choice `unit.power` (new tag `spectrum.level_unit`, Units
   rule above); `ref_level` unit follows, the frame channel and y unit follow, `provenance` carries the selection; a
   change sets `schema_changed`. Model change: the new tag and the Units rule. Bench: `UNIT:POW?` after
   `UNIT:POW DBUV`-class reads left as found (the open sequence already writes `UNIT:POW DBM`, fsh.md §2b — the step
   must read the unit at open instead of forcing it, and restore what it finds at close).
2. **P5p-2 — FSH transducers.** `correction.transducer[1|2].state` (boolean), `.select` (text, any name), `.unit`
   (read-only); `shapes_data`; the frame unit follows an active field-strength transducer; no listing (option (a) of
   the Transducers section) unless the owner allows the read-only `MMEMory:CATalog?`. Model change: none. Bench:
   `CORR:TRAN1?`, `CORR:TRAN1:SEL?`, `CORR:TRAN1:UNIT?`.
3. **P5p-3 — FSH position.** The read-only `position.*` parameters of the GPS section, polled by the existing status
   poll only when `SYST:POS:GPS:CONNected?` answers connected (one extra query per poll, or none when the receiver is
   off); no state change. Model change: none (or the single tag if the owner wants it). Bench: `SYST:POS:GPS?`,
   `SYST:POS:GPS:CONN?`, `SYST:POS:LAT?`, `SYST:POS:VAL?`.
4. **P5p-4 — FSH trigger, impedance, reference source.** The P7b rows fsh.md §4 already lists: `trigger.source`,
   `trigger.slope`, `input_impedance`, `clock.source` from fields 17–20 of the settings query. Model change: none.
5. **P5p-5 — units and corrections of the other analyzers.** Siglent `:UNIT:POWer` + `:CORRection:CSET<n>` table,
   Rigol `:UNIT:POWer` + `:CORRection:CSET<n>`, FieldFox `:SENSe:AMPLitude:UNIT` + antenna corrections + `:POWer:EXTGain`,
   tinySA `ext_gain`. Model change: the Units rule covers all of them; the CSET points fit a `table` parameter.
6. **P5p-6 — RBW filter type and VBW where missing.** Siglent `:FILTer:TYPE`, Rigol `:EMIFilter:STATe`, RSA `vbw`
   (already a later row), FieldFox RBW/VBW auto rows; untagged choices. Model change: none, or one tag
   `spectrum.rbw_filter` if layer 2 wants the ENBW of the window.
7. **Layer 2 items — P6 and P5m.** Markers, N-dB-down, noise marker, frequency-counter display, channel power, ACLR,
   OBW, SEM, limit lines, trace averaging and hold, and the waterfall (P5m) are computed from frames
   ([architecture](architecture.md), [measurement](measurement.md)); the device's native results (FSH `CALC:LIM:ACPower:*:RESult?`
   and friends, Siglent/Rigol `:FETCh:*`/`:MEASure:*`) become read-only parameters or actions when P7b exposes the FSH's,
   and layer 2 shows them. No plugin step before P6 needs them.

Function counts per group: Frequency/Span 10, Amplitude 13, Bandwidth 4, Sweep 6, Trace 8, Marker 11, Measurements 11,
Limit lines 4, Display 7, System 11 — 85 rows, plus the mode groups of §11.