# Audit Q7: LibreVNA (VNA, spectrum analyzer, generator)

Sources: **PG** = LibreVNA SCPI programming guide (`Documentation/UserManual/ProgrammingGuide.tex`, github.com/jankae/LibreVNA, fetched with `gh api` 2026-12-13);
**DP** = device protocol v13 (`Documentation/DeveloperInfo/Device_protocol_v13.tex`, same repo; v12 in `USB_protocol_v12.tex`) - the USB/Ethernet packets Q4
will speak; **MAN** = user manual (`Documentation/UserManual/manual.tex`); **LV** = [doc/plugins/librevna.md](../plugins/librevna.md) (§2 commands, §4 schema);
**SCH** = `plugins/librevna/src/schema.cpp`; **QP** = [doc/plan.md](../plan.md) Q section.

Schema today (LV §4, SCH): `mode` (analyzer/network_analyzer/generator), `sweeping`, `firmware`, `hardware`, `status.pll_unlocked/level_error/adc_overload`,
`calibration.active`, `continuous`, `single_sweep`; VNA: `sweep.start/stop/center/span/points`, `if_bandwidth`, `trace[1].average_count`, `generator.level`
(stimulus), `s_parameters.select` (forward/full/other), stream `s_parameters`; analyzer: `sweep.*`, `rbw`, `detector`, `dft_window`, `trace[1].mode`,
`trace[1].average_count`, `generator.output/level/offset/port` (tracking generator), stream `spectrum`; generator: `generator.frequency/level/port/output`.
The LibreVNA has no front panel (the GUI is its panel), so "front panel" = LibreVNA-GUI (MAN) and the protocol (DP).

**Q4 (2026-12-13): the plugin speaks the device protocol over USB itself, no LibreVNA-GUI at run time or for tests**
([librevna.md](../plugins/librevna.md)); the rows this step closes are marked "Q4 ✓" below, and the marks land with the step's merge.
`s_parameters.select` loses its `other` choice (it described the GUI's traces) and `calibration.active` reads `None` always until Q8. The Q7d/Q7e rows
stay for Q7.

## Frequency and sweep (VNA)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Start/stop/center/span, full, zero | `VNA:FREQ:START/STOP/CENTer/SPAN/FULL/ZERO` (PG) | start/stop/center/span | full and zero are UI helpers; zero span VNA sweep (time domain at one frequency) unverified | - |
| Points, IFBW, averaging | `VNA:ACQ:POINTS/IFBW/AVG`, `AVGLEVel` (PG) | `sweep.points`, `if_bandwidth`, `trace[1].average_count` | no average progress read-back | - |
| Stimulus level | `VNA:STIM:LVL` (PG); `cdbm_excitation_start/stop` (DP SweepSettings) | `generator.level` | none | - |
| Log / linear spacing | `VNA:SWEEPTYPE LIN\|LOG` (PG); `LOG` bit (DP) | open writes LIN; LV §4 row "later" | log sweep | Q7d |
| Power sweep | `VNA:SWEEP POWER`, `VNA:POW:START/STOP`, `VNA:STIM:FREQ` (PG); start/stop power fields (DP) | none (LV "later") | S-parameters vs power, compression | Q7d |
| Dwell time | `VNA:ACQ:DWELLtime` (PG) | none (LV "later") | settle time per point (DUT with slow response) | Q7d |
| Acquisition limit | `VNA:ACQ:LIMit` (PG) | none | stop after N sweeps | Q7d (check) |
| Progress | `VNA:ACQ:FREQuency/POWer/TIME` (PG) | used internally | none | - |

## Traces, parameters, math

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| S11, S21, S12, S22 | `VNA:TRACe:NEW/PARAMeter` (PG); VNADatapoint carries all four per point (DP) | `s_parameters.select` forward/full | none | - |
| Trace types: live, memory, math, pause | `VNA:TRACe:TYPE`, `PAUSE/RESUME/PAUSED` (PG); GUI trace data sources and math operations (MAN §Traces: median filter, TDR, gating, DFT, expressions) | none | memory traces and trace math are planned in the server | Q6 |
| Trace min/max values | `VNA:TRACe:MAXFrequency/MINFrequency/MAXAmplitude/MINAmplitude` (PG) | none | layer 2 computes | Q5 |
| Touchstone output | `VNA:TRACe:TOUCHSTONE` (PG) | none | export | Q11 |
| Time domain (TDR, gating) | GUI math operations (MAN §Traces) | none | VNA time domain | Q6 / later |
| Smith, polar, Z/Y, VSWR, group delay, limit lines, eye diagram, waterfall | GUI graphs (MAN §Graphs) | web UI views (doc/webui.md) | which views the UI offers for `s_parameters` is the web UI audit, not a plugin gap | Q5 |
| Markers (peak, delta, lowpass/highpass/bandpass, TOI, phase noise, P1dB, linked) | GUI markers (MAN §Markers) | none | layer 2 | Q5, Q9 |

## Calibration and de-embedding

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Active calibration | `VNA:CAL:ACTive?`, `ACTivate`, `NUMber`, `RESet`, `TYPE`, `ADD`, `MEASure`, `BUSY`, `SAVE`, `LOAD` (PG) | `calibration.active` read-only | LibreVNA-GUI keeps the calibration; Q4 removed the GUI (Q4 ✓ 2026-12-13) so the server must compute it | Q8 |
| Calibration kits and standards | `VNA:CAL:KIT:*`, open/short/load/reflect/through/line (PG) | none | kit definitions | Q8 |
| Electronic calibration (LibreCAL) | MAN §Electronic Calibration | none | LibreCAL plugin | Q8 |
| De-embedding: port extension, 2xThru, matching network, impedance renormalisation | `VNA:DEEMBedding:*` (PG) | none | server-side math | Q6 / Q8 (unverified) |
| Source amplitude calibration, receiver amplitude calibration (absolute level for SA and generator) | MAN §Amplitude Calibration; `RequestSourceCal`, `SourceCalPoint`, `RequestReceiverCal`, `ReceiverCalPoint` (DP) | not read; the firmware applies the stored tables through the ARC/AC bits the plugin sets as the GUI does (librevna.md §2e) | the device holds correction tables; the ASC/ARC flags apply them (see native table) | Q7e |

## Spectrum analyzer mode

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Start/stop/center/span | `SA:FREQ:*` (PG) | yes | none | - |
| RBW | `SA:ACQ:RBW` (PG); `RBW` UINT32 (DP SpectrumAnalyzerSettings) | `rbw` (no auto) | none | - |
| Window | `SA:ACQ:WINDow NONE\|KAISER\|HANN\|FLATTOP` (PG) | `dft_window` | none | - |
| Detector | `SA:ACQ:DETector +PEAK\|-PEAK\|NORMAL\|SAMPLE\|AVERAGE` (PG) | `detector` | none | - |
| Averaging | `SA:ACQ:AVG`, `AVGLEVel` (PG) | `trace[1].average_count` | none | - |
| Trace type | `SA:TRACe:TYPE` overwrite/maxhold/minhold (PG) | `trace[1].mode` | none | - |
| Traces PORT1, PORT2 | `SA:TRACe:LIST/NEW/DELete/PARAMeter` (PG) | `trace[1]` (PORT1) only (LV "later") | PORT2 trace: second input | Q7d |
| Signal ID | `SA:ACQ:SIGid` (PG); `SID` bit (DP) | none (LV "later") | image rejection: removes mixer images | Q7d |
| Points | not settable (1001 in the GUI, `pointNum` in DP) | `allowed` 1001 | the protocol takes `pointNum`; the SCPI server does not (unverified) | Q7e |
| DFT mode | `DFT` bit (DP) | not set | speed-up for low RBW | Q7e |
| Tracking generator: on/off, port, level, offset | `SA:TRACKing:ENable/PORT/LVL/OFFset` (PG) | yes (`generator.*`) | none | - |
| Tracking generator normalisation | `SA:TRACKing:NORMalize:ENable/MEASure/LVL` (PG) | none | scalar response normalisation (needed for filter measurements without a VNA calibration) | Q7d |
| Zero span | `SA:FREQ:ZERO` (PG); the `SpectrumAnalyzerResult.us` field natively (DP) | level vs time on the device's own time axis | Q3's definition, delivered natively (Q4 ✓ 2026-12-13, librevna.md §2d) | Q4 ✓ |
| Ref level, attenuation, preamp | none (no such hardware) (LV §4 "Not offered") | n/a | none | - |

## Generator

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Frequency, level, port 1/2/off | `GEN:FREQ/LVL/PORT` (PG); Generator packet with ports 1-4 (DP) | yes | none | - |
| Amplitude correction | `AC` bit (DP) | the plugin sets it to 1 as the GUI does (librevna.md §2e); the correction tables stay unexposed | applies the source calibration | Q7e |
| Sweep, modulation | none (CW only) | n/a | none | - |

## I/O, reference, status, system

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Reference input/output | `DEV:REF:OUT 0\|10\|100`, `DEV:REF:IN INT\|EXT\|AUTO` (PG); `Reference` packet (DP) | none (LV "later") | frequency reference choice; essential next to a second instrument | Q7d |
| Temperatures | `DEV:INF:TEMP?` (source PLL, 1.LO, CPU) (PG, hardware version 1); DeviceStatus fields (DP) | none (LV "later") | read-only | Q7d |
| Status flags | `DEV:STA:UNLO/ADCOVER/UNLEV` (PG) | yes | `LIM:MAXHARMonicfrequency` unverified | - |
| Limits, firmware, hardware | `DEV:INF:*` (PG) | yes | none | - |
| Mode, connect, device list | `DEV:MODE/CONN/LIST` (PG) | yes | none | - |
| Firmware update | `DEV:UPDATE`; `ClearFlash`, `FirmwarePacket`, `PerformFirmwareUpdate` (DP) | none; never-send | out of scope: stored firmware | - |
| Preferences, GUI setups | `DEV:PREF`, `DEV:SETUP:SAVE/LOAD` (PG) | none | GUI concepts, vanish with Q4 | - |
| Compound device (several LibreVNAs as one) | MAN §Compound Device; DP sync modes | none | 4-port measurements with two units | Q7e |

## Beyond LibreVNA-GUI: what the device protocol offers (for the native driver, Q4)

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Standby sweep + `InitiateSweep` | `SO` bit, `InitiateSweep` (DP): sweep on demand with low latency | n/a (SCPI) | faster single sweeps | Q7e |
| Stages / up to four ports | `Stages` bitmap P1-P4 stage numbers (DP SweepSettings) | n/a | the hardware is 2-port; four stages only for synchronised devices (unverified) | Q7e |
| Fixed power / attenuator step (`FP`), suppress peaks (`SP`) | DP SweepSettings | not exposed by the GUI beyond defaults | trade accuracy vs steps | Q7e |
| Multi-device sync, external trigger | `syncMode`, `SM`, `SetTrigger`, `ClearTrigger` (DP) | none | trigger in/out and synchronised sweeps | Q7e |
| Apply source/receiver amplitude corrections | `ASC`, `ARC` bits (DP SpectrumAnalyzerSettings) | the plugin sets ARC to 1 and never ASC, as the GUI does (librevna.md §2e); exposing the choice stays open | with the cal tables above | Q7e |
| Reference config incl. forced external | `Reference` (DP) | none | same as REF row | Q7d |
| Frequency correction | `RequestFrequencyCorrection`, `FrequencyCorrection` (DP) | none | read the device's ppm; write is a stored calibration: never-send | Q7e |
| DeviceConfig: 1.IF frequency, ADC prescaler, DFT phase increment | DP (hardware version 1) | none | service use; not offered | - |
| ManualControl: PLLs, switches, attenuator, amplifiers, ADC samples | `ManualStatus`, `ManualControl` (DP); `MAN:*` (PG) | none; never-send | lab-level debugging; owner decides whether a "service" view ever appears | - |
| Acquisition frequency settings | `RequestAcquisitionFrequencySettings` (DP v12) | none | unverified | - |
| Status updates on/off, device status | `StartStatusUpdates`, `StopStatusUpdates`, `RequestDeviceStatus` (DP) | the plugin reads the status packets the device sends on its own and requests them with `RequestDeviceStatus` (Q4 ✓ 2026-12-13); it never sends `Start`/`StopStatusUpdates` | closed | Q4 ✓ |
| Ethernet transport | DP §Ethernet interface, device discovery | none | the owner's Q4 decision says one path, USB: the Ethernet interface stays unimplemented (librevna.md §7 L5) | excluded |

## Summary and surprises

Complete: frequency and sweep basics, IFBW, stimulus, SA RBW/window/detector/averaging/trace type, tracking generator port/level/offset, generator.
Partial: VNA (no log/power sweep, dwell), SA (PORT2 trace, signal ID, normalisation), status (no temperature), reference (none). Missing: calibration and
de-embedding (Q8), amplitude calibration tables, sync/trigger. Surprise: LV §4 shows `trace[n].mode` for the VNA and `dwell_time`, `sweep.type` as
"later" rows, which the schema agrees with; the doc and schema do not disagree anywhere. DP v13 (2026) is newer than the v12 file the repo's older docs may name.
