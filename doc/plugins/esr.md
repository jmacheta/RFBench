# Plugin `esr`: Rohde & Schwarz ESR and ESRP

The test receivers ESR3, ESR7, ESR26, ESRP3 and ESRP7 in the receiver and the spectrum analyzer mode.

**Not tested on an instrument.** The plugin follows the user manuals (ESR 1175.7068.02 version 13, ESRP firmware 2.17) and is tested
against a fake that answers as they say (`plugins/esr/tests/fake_esr.hpp`). What the manuals leave open is listed in
[open questions](#open-questions). The ESCI and ESPI have other commands and are refused.

## Identity and connection

- SCPI over a raw TCP socket, port 5025, lines ending `\n`.
- Address: `esr:<host>[:<port>][?record=<file>]`.
- `*IDN?` must answer `Rohde&Schwarz,<model>,<serial>,<firmware>` with one of the five models, with or without a hyphen (`ESR-7`).
  The answer can be changed on the instrument; it has to be the factory one.
- Discovery asks only configured addresses for `*IDN?` (3 s to connect, 2 s for the reply); an open one is listed without asking.
- Highest frequency: ESR3 and ESRP3 3.6 GHz, ESR7 and ESRP7 7 GHz, ESR26 26.5 GHz.

## Commands

`transport::Scpi` with the error queue `SYST:ERR?`; each setting is checked on its own. Numbers of a trace come in `FORM REAL,32`
(a block `#<d><length>` of float32, little endian), lists in `FORM ASC`.

| Command | Meaning |
| --- | --- |
| `*IDN?`, `*OPT?`, `*CLS`, `*ESR?`, `*OPC`, `*OPC?`, `SYST:ERR?` | identity, end of a measurement (bit 0), errors |
| `*RST` | action `preset`; it ends in the receiver mode |
| `INST?`, `INST REC`, `INST SAN` | mode; other modes are refused at open, `Spectrum 2` … `4` count as the analyzer |
| `INIT2…` in the receiver mode, `INIT…` in the analyzer mode | one measurement; window 1 of the receiver mode is its bargraph |
| `INIT2:FME`, `FME:AUTO ON`, `ABOR` | final measurement without a key press at every peak, abort |
| `TRAC? TRACE<1–6>`, `SINGLE`, `PLIST<1–6>`, `FINAL<1–6>`, `TRAC:X? TRACE1` | levels, readings, peak list, final results, frequencies |
| `CALC:PSE`, `:CLE`, `:ADD <Hz>` | peak search, the peak list |
| `DET:REC <up to 3>` | detectors of the readings |
| `SCAN:RANG:COUN`, `SCAN<1–10>:STAR`, `STOP`, `STEP`, `BAND:RES`, `TIME`, `INP:ATT`, `INP:ATT:AUTO`, `INP:GAIN`, `INP:GAIN:AUTO`, `INP:TYPE` | scan ranges |
| `STAT:QUES?;:STAT:QUES:POW?` | bit 8 → `uncalibrated`; bits 0 and 2 → `overload` |

Every other setting is one row of the table in `plugins/esr/src/settings.cpp`: id, command, form, range, tag.

**Never send:** `SYST:SHUT`, `SYST:REB`, `SYST:FIRM:UPD`, `SYST:PASS…`, `SYST:COMM…`, `SYST:LXI…`, `SYST:IDEN…`, `SYST:LANG`;
`CAL…` and `*CAL?` (an alignment); `MMEM…` other than queries; `DIAG…`; `INP:ATT:PROT` (it opens the input to less than 10 dB of
attenuation: use the key of the instrument).

## Open, read, write, close

- **Open changes nothing.** Each setting is asked once on its own. One the instrument refuses (an option it lacks) is left out of the
  schema and logged; the same holds for the columns of the scan ranges. After that all settings are read in one line of queries.
- A query without a reply after 300 ms is followed by `SYST:ERR?`: an error means that it was refused, else its reply is waited for (5 s).
- A number is clamped to its range before it is sent. A setting the instrument refuses is `rejected` with the text of its error queue.
- After a write everything is read back; what differs is `coerced`. An automatic is written before its value, which switches it off.
- A write that shapes the data ends a running measurement with `ABOR`; a single one starts again.
- The front panel is looked at every 10 s between measurements.
- When nobody watches, and at close, `INIT:CONT ON` is sent if the instrument was measuring continuously when it was opened.

## Receiver mode

Streams: `level` (readings of up to three detectors at `receiver.frequency`, while no scan runs) and `scan` (one frame per whole scan).

| Id | Unit, values | Command |
| --- | --- | --- |
| `receiver.frequency`, `.rbw`, `.rbw.auto`, `.filter`, `.time` | Hz, Hz, –, choice, s | `FREQ:CENT`, `BAND`, `BAND:AUTO`, `BAND:TYPE`, `SWE:TIME` |
| `receiver.attenuation`, `.attenuation.auto`, `.preamp`, `.preamp.auto`, `.input` | dB | `INP:ATT`, `INP:ATT:AUTO`, `INP:GAIN:STAT`, `INP:GAIN:AUTO`, `INP:TYPE` |
| `receiver.demodulation`, `.volume` | AM, FM; 0–1 | `DEM`, `SYST:SPE:VOL` |
| `level[1–3].detector` | detectors | `DET:REC` |
| `scan.ranges` | table | `SCAN…` |
| `scan.method`, `scan.steps` | stepped, time domain (option K53); as in the ranges, from the RBW | `FREQ:MODE`, `SWE:SPAC` |
| `detector`, `trace[2–6].enabled`, `.detector`, `trace[1–6].mode`, `trace[1].average_count` | | `DET<t>`, `DISP:TRAC<t>`, `:MODE`, `SWE:COUN` |
| `peaks.method`, `.count`, `.subranges`, `.per_subrange`, `.excursion`, `.margin` | | `CALC:PSE:METH`, `:SUBR`, `:SUBR:PCO`, `CALC:MARK:PEXC`, `CALC:PSE:MARG` |
| `scan.peaks`, `final[1–6].detector`, `final.time`, `scan.final` | | `TRAC? PLIST`, `DET<t>:FME`, `FME:TIME`, `TRAC? FINAL` |
| `ref_level`, `display.range` | | `DISP:TRAC:Y:BOTT` plus the range, `DISP:TRAC:Y` |

- **Readings** come from `TRAC? SINGLE`, which names no detector: the instrument sends peak, min peak, quasi-peak, average, RMS in this
  order, whatever order they were set in. The plugin sorts `level[n]` the same way, so a new detector can move to another `n`. If the
  number of levels is not the number of detectors, the readings stop with a warning until a setting changes.
- **Scan ranges.** With no range in its table the instrument scans from `FREQ:STAR` to `FREQ:STOP` with the settings of the receiver.
  This is shown as one range; writing the table puts the range into the instrument.
- **Frequencies of a scan.** A trace holds levels only. For stepped scans with the steps of the ranges the frequencies are computed from
  the table; if the number of points differs, `TRAC:X?` is asked, and one range alone is divided evenly. A scan whose points stay unknown
  is an error, never a guess. The point where two ranges meet is shown once.
- **Peaks.** The instrument puts a written frequency on its traces and reads the levels itself. Limit lines of the instrument are not
  read: limits are those of RFBench.

## Spectrum analyzer mode

One stream `spectrum`, up to six traces, `sweep.points` 101–32001. Settings as of any analyzer (`sweep.*`, `rbw`, `vbw`, `ref_level`,
`attenuation`, `preamp`, `sweep_time`, `trigger.*`), with `rbw.filter`, `sweep.type` and `input.preselector` besides. `trigger.level` is
in % for the video trigger, in V for the external one and in dBm for the IF power. Span 0 is zero span, its x axis is the sweep time.

## Not offered

The real-time mode, IF analysis, the live blocks of a running scan (`TRAC? SCAN`), fixed-frequency scans, the control lines of an
artificial mains network, transducer factors and limit lines of the instrument.

## Open questions

- Whether the numbers of `FORM REAL,32` are little endian, as on the FSH.
- The last point of a range when its width is no multiple of the step, and whether two ranges that meet measure the point twice.
- Whether `TRAC:X?` answers in the receiver mode; the manual lists it for the analyzer.
- The place of CISPR average and CISPR RMS in `TRAC? SINGLE` when average or RMS is on too.
- What the queries of the peak list answer before the first search. A refusal counts as an empty list.
- Whether the readings go on while the bargraph is set to single on the front panel.

To answer one on an instrument, start the server with `--log-level trace` or open the address with `?record=<file>`.

## Tests

`rfbench_ut_esr` and `rfbench_conformance_esr` run against the fake, `rfbench_fuzzer_esr_reply` and `rfbench_fuzzer_esr_state` the parsers
and a whole session.
