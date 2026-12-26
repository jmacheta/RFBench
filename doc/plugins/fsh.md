# Plugin `fsh`: Rohde & Schwarz FSH4, FSH8, FSH13 and FSH20

The plugin implements the spectrum analyzer mode, the device settings, the device's marker results (counter, noise,
N dB down), the tracking generator and the network analyzer mode. Other marker functions are layer 2's; the native
measurements, other modes, DTF and the power meter are not offered.

## 1. Identity and connection

- SCPI over a raw TCP socket, port 5555, lines ending `\n`. Over USB the FSH is a network device (RNDIS) at
  `172.16.10.10`, so one TCP transport covers both.
- Address: `fsh:<host>[:<port>][?record=<file>]` (port 1–65535, default 5555; no second `:`).
- `*IDN?` answers `Rohde&Schwarz,FSH20,<serial>,V3.50`: the plugin accepts exactly 4 parts, `Rohde&Schwarz` and
  `FSH4|FSH8|FSH13|FSH20`. `*OPT?` lists options (K40 remote control, K42 vector measurements, K43 EMI, K15/K16
  interference; K45 vector voltmeter); reported unchanged, the instrument refuses what it lacks.
- One connection per open device; the FSH accepts a second connection, but the plugin never connects to an open address.
- **Discovery**: configured addresses (`*IDN?` only, 3 s connect, 2 s reply; open ones are listed `in_use` without
  connecting; same host and port are one entry), and USB entries with vendor 0x0aad and product `FSHn` as
  `fsh:172.16.10.10`. No port is probed.

## 2. Command protocol

`transport::Scpi` with terminator `\n` and error queue `SYST:ERR?`, timeout 5 s; a checked command reads the queue until
`0,"No error"`. A query discards unread input first. An abort happens only on close or cancel: pause and idle wait for
the reply, because an abandoned reply would answer the next query.

The plugin sends only these (a test checks every recording):

| Command | Meaning |
| --- | --- |
| `*IDN?`, `*OPT?`, `*CLS`, `*ESR?`, `SYST:ERR?` | identity, status clear, operation complete (bit 0; `0x3C` errors) |
| `INST?`, `INST SAN`, `INST NAN` | mode; a switch takes 4–16 s, the old mode answers briefly, then nothing until the new one is up |
| `*CLS;:INIT;*OPC`, `INIT:CONT ON\|OFF`, `ABOR` | start one measurement, continuous sweep, abort |
| `FREQ:SPAN/CENT/STAR/STOP <Hz>`, `FREQ:MODE SWE` | window; `STAR` below 100 kHz is refused in `NAN` |
| `FREQ:OFFS`, `FREQ:CENT:STEP <Hz>` | frequency offset, center step |
| `BAND`, `BAND:VID <Hz>`, `BAND:AUTO`, `BAND:VID:AUTO`, `INP:ATT:AUTO`, `SWE:TIME:AUTO`, `INP:GAIN:STAT <ON\|OFF>` | bandwidths and auto switches |
| `INP:ATT`, `SWE:TIME`, `SWE:COUN`, `DET`, `DISP:TRAC:MODE` | `WRIT MAXH MINH AVER`; `APE POS NEG SAMP RMS` |
| `DISP:TRAC:Y:RLEV`, `:RLEV:OFFS`, `DISP:TRAC:Y`, `:Y:RPOS`, `:Y:SPAC` | reference level, offset, range (dB, whole, 1–150), position, `LOG\|LIN` |
| `TRIG:SOUR`, `TRIG:SLOP`, `TRIG:LEV:VID`, `INP:IMP`, `ROSC:SOUR`, `UNIT:POW` | trigger `IMM EXT INT VID`, `POS NEG`, %, 50\|75, `INT\|EXT`, level unit |
| `TRAC:DATA? TRACE1\|TRACE2`, `FORM ASC`, `FORM REAL,32` | 631 points; ASCII list or IEEE block `#4<4 digits>` of float32 LE + `\n` |
| `STAT:QUES?;:STAT:QUES:POW?` | bit 10 UNCAL, bit 4 temperature → `uncalibrated`; POW bit 2 → `overload` |
| `SYST:POW:SOUR?`, `:STAT?` | `ADAP\|BATT`; percent, `99.1e+36` when none |
| `SYST:POS:GPS ON\|OFF`, `:GPS?`, `:GPS:CONN?`, `:GPS:CORR:FREQ?`, `:VAL?`, `:LAT?`, `:LONG?`, `:ALT?`, `:GPS:SAT?`, `:GPS:QUAL?` | GPS receiver (R&S HA-Z240) |
| `MMEM:CDIR?`, `MMEM:CDIR '\Public\Transducers'`, `MMEM:CAT?`, `CORR:TRAN<c>[:SEL] …`, `:STAT?`, `:UNIT?` | transducer factors, see §3 |
| `*RST` | action `preset`: the PRESET key (manual p. 35); then `INST?` is polled as after a mode switch, and the former mode is entered again if it changed. Not verified on hardware |
| `CALC:MARK1 …` (state, X, `COUN`, `FUNC:NOIS`, `FUNC:NDBD`) | marker result actions |
| `MEAS:FUNC:SEL S12\|S22`, `MEAS:FORM MPH`, `SOUR:TG:POW <dBm>`, `SOUR:TG:AUTO?`, `SOUR:TG:AUTO ON`, `CAL:MODE?`, `CAL:STAT?` | network analyzer |

**Never send:** `SYST:PRES`, `SYST:COMM:*` (network address); any calibration command (`CALC:CALKit*`,
calibration start — only the queries `CAL:MODE?` and `CAL:STAT?`); `MMEM` store, load, copy or delete; `SOUR:TG`
beyond the three above; `MEAS:PORT` writes; `INST` other than `SAN` and `NAN`.

The settings query is one `;:`-joined line of 27 fields: center, span, RBW, RBW auto, VBW, VBW auto, detector, trace
mode, sweep count, reference level, offset, attenuation, auto, preamp, sweep time, auto, trigger source, slope,
impedance, reference, display range, level unit, frequency offset, reference position, Y scale, video trigger level,
center step. The `NAN` query has 11: center, span, IF bandwidth, sweep time, auto, count, trace mode, S-parameter, TG
level, user calibration, continuous. Combined lines use `;:` — the FSH drops a query that follows a bare `;` — and
include only queries that answer in the mode (§3).

## 2a. Models

Highest frequency: FSH4 3.6 GHz, FSH8 8 GHz, FSH13 13.6 GHz, FSH20 20 GHz; lowest center 9 kHz; 631 points. The
plugin enforces none; the device refuses or clamps.

## 2b. Open and close

Open: `*IDN?`, `*OPT?`, `*CLS` (not checked: a stale queue entry would fail the first checked command), `INST?` (`SAN`
or `NAN`, anything else fails the open with "write mode analyzer to return"), the mode's settings query, the power
queries, then in `SAN` the transducer catalog and GPS state. **The open changes no state** (mode, sweep and trigger
included) besides the two transducer directory writes, which are restored. In `NAN` the transducer and GPS reads wait
for the first switch to the analyzer. The GPS position is read only while the receiver is on and connected.

**Mode switch** (only on a write of `mode`): `INST SAN|NAN`, then poll `INST?` until it answers the target (18 s limit,
`busy_until`), wait 300 ms, `*CLS`. It sends no generator command: in `NAN` the tracking generator runs at the level the
instrument holds.

**Close** writes `ABOR` for a pending measurement, `FORM ASC` if in `REAL,32`, `INIT:CONT ON` if the FSH sweeps
continuously (the front panel's normal state), and nothing else.

## 2c. Read, write, run

- A read of `mode` asks `INST?`; a mode found different rebuilds the schema and is reported by the next `acquire`. A
  full read re-reads the transducer catalog; a read of a transducer id reads only its state.
- **Write order** (results in request order): `mode` first; then transducers (`.select` before `.state`, both channels),
  `unit.power`, `freq.offset`/`sweep.center_step`, window, RBW, VBW, trace mode and count before the detector,
  attenuation auto on, reference level and display, attenuation off and value, preamp, sweep time, input and trigger and
  clock, `gps.receiver`, `continuous`. In `NAN`: `mode`, `generator.level`, window, `if_bandwidth`,
  `s_parameters.select`, `continuous`. Entries after a mode write are checked against the target mode's schema.
- Each auto switch is written before its value; a lone value switches the auto off.
- **Window:** `start`, `stop`, `center`, `span` act in request order on (center, span) of the last read; a start above
  stop collapses to the smallest span the FSH takes (10 Hz), the written edge winning (`coerced`). In `SAN` the writes
  are `FREQ:MODE SWE`, `FREQ:SPAN`, `FREQ:CENT`; in `NAN` only `STAR`/`STOP`, in the order that keeps start < stop.
  Span 0 is zero span.
- A write with a `shapes_data` entry aborts a pending measurement (`ABOR`, `*CLS`); in continuous mode it only drops a
  frame held from a partial trace read. Every write that sent settings ends with one settings query; differences are
  `coerced`, and the sequence rises once. A unit change and a transducer command that moves the axis unit are schema
  changes. A refused command marks its entries `rejected` with the queue message.
- Actions `single_sweep` (arms) and `frequency_counter`, `noise_marker`, `ndb_down` (not in `NAN`, not in zero span):
  save marker 1 (state, position, counter, noise, N dB states and distance), place it, switch the function on, run one
  synchronised sweep, read the result, restore everything (also on cancel or timeout). The counter's first answer after
  the sweep can be the no-value sentinel and is asked again after 500 ms; `NDBD <db>` alone leaves the state off, so
  `STAT ON` follows. A sentinel answer carries no value.

## 2d. acquire

Each call checks `INST?` once (a front-panel mode change is reported with a schema change). Every wait checks for a stop
at least every 50 ms; `close` returns at once, `pause`/`idle` leave a pending measurement to continue later.

**Continuous** (`continuous` true): `INIT:CONT ON`, wait one sweep time + 100 ms after the start or a settings write,
then `TRAC:DATA? TRACE1` per frame in `FORM REAL,32` (held for the watch, ~18 frames/s over VPN at 20 ms sweeps).
Right after a start the reply is empty (`#10`) or short while the trace register fills (up to ~2 s): the query is
repeated, up to 5 s. A 10 s status poll reads flags, reference level, range, unit, GPS state, trigger source, slope,
impedance and reference, so front-panel changes reach the plot. Other settings are read only by `read`. With an
external or video trigger the FSH does not sweep and continuous mode delivers no frame ("waiting for trigger"), since
the end of a triggered sweep cannot be synchronised. Ending the watch writes `FORM ASC` and `INIT:CONT ON`.

**Single** (`single_sweep`): `FORM ASC`, `INIT:CONT OFF`, `TRIG:SOUR <user's>`, `*CLS;:INIT;*OPC`, poll `*ESR?` every
20 ms (the FSH answers during a sweep), then flags and `TRAC:DATA?`. Time estimate `count × (sweep_time + 0.3 s)`; the
limit is max(60 s, 2 × estimate), after which the measurement is lost and the next call restarts. A trigger wait has no
limit.

**Network analyzer:** the same, but with the setup `FORM ASC`, `SOUR:TG:AUTO?` (write `AUTO ON` only if off — that write
re-derives the window, so the window is written back), `MEAS:FORM MPH`; the frame reads `TRACE1` (magnitude dB) and
`TRACE2` (phase degrees) and delivers the complex channel `s12` or `s22`. After a measurement `CAL:STAT?` is read.

**Frame:** `spectrum`/`trace[1]` over `center ± span/2` (zero span: 0 to sweep time in s), the level unit of
`UNIT:POW`, provenance with every `shapes_data` value and the GPS position. A trace of a max/min/average mode covers
`average_count` sweeps.

## 2e. Commands per frame and per write

| | |
| --- | --- |
| Frame, continuous | 1 query (`TRAC:DATA?`), `FORM REAL,32` once per watch; in `NAN` 2 queries |
| Frame, single | `*CLS;:INIT;*OPC`, `*ESR?` polls, flags, trace: ~1 s |
| Status poll | 1 line (+1 for the position while GPS is connected) |
| Write | one checked round trip per command, then one settings query |
| Open, full read | settings and power queries, transducer catalog (4 round trips + `SEL?` ×2 + state), GPS state |

## 3. Quirks

- **Settings persist** between sessions, including the transducer selection; the open reads and leaves them. The error
  queue belongs to the instrument and survives reconnecting.
- **Unanswered queries** drop their field from a combined line (shifting the rest) and leave errors in the queue
  (`-113`, `-200`, `-350` on overflow). In `NAN` these get no reply: `BAND:VID?`, `INP:ATT:AUTO?`, `DISP:TRAC:Y*`,
  `INP:GAIN:STAT?`, `TRIG:LEV:VID?`, `CORR:TRAN<c>:SEL?`, `SOUR:TG:STAT?`/`FREQ?` with AUTO on, `CAL:STAT?` before a
  sweep. In `SAN` all `SOUR:TG` and `CAL:*` queries are undefined.
- **Coupling.** VBW auto = 10 × RBW; sweep time follows RBW and span (auto ≥ 20 ms; manual 10 ms is refused). RBW and
  attenuation off-step values are rounded; out of range is refused (span 30 GHz: `-222`), not clamped. The trace mode
  does not change the detector. Attenuation up to 40 dB, also with the preamp.
- **Level offset** is included in `DISP:TRAC:Y:RLEV?`. No battery: `SYST:POW:STAT?` answers `99.1e+36`.
- **Maximum input** (data sheet): +30 dBm with attenuation ≥ 10 dB, +20 dBm below (`max_input_level`, analyzer mode).
- **Units.** A unit change converts the reference level. Without a transducer only `DBM DBUV DBMV V W` are accepted
  (`DUVM DUAM V_M W_M2` give `-221`). A `DBVM` primary moves the axis to dBµV/m (only `DUVM V_M W_M2`), a `DBAM` one
  to dBµA/m (only `DUAM`), a `DB` factor leaves the unit and shifts the reference level by its value.
- **Transducers** are files in `\Public\Transducers`: `pritrd` (primary, channel 1), `sectrd` (secondary, channel 2),
  `isotrd` (not offered). `CORR:TRAN<c>:SEL` with a name that does not exist **creates a new factor**: send only names
  from the catalog just read, never `''`. `STAT?`/`UNIT?` while no factor is selected get no reply and **hang the
  connection** until it is reopened: never send them then. `SEL?` answers the factor's label, which need not be the file
  name, and `''` when none; the plugin keeps the written file name. There is no deselect.
- **GPS** queries answer in every receiver state. `CORR:FREQ?` answers `1` when inactive (the manual says 0); `QUAL?`
  answers short forms (`INS`), matched as a prefix of at least three letters. While `VAL?` is 0 the coordinates are
  placeholders and are not reported.
- **Triggers.** `VID` is accepted only in zero span (`-221` elsewhere), `IMM EXT INT` otherwise. While waiting for an
  absent external trigger the queries still answer, `TRAC:DATA?` returns an empty block and `ABOR` ends the wait.
  `TRIG:LEV:VID` (0–100 % of the reference level) is accepted in every span.
- **75 Ω** assumes the R&S RAZ pad and corrects levels (5–6 dB on a direct 50 Ω cable); `ROSC:SOUR EXT` with no signal
  is accepted and no lock state is reported. `FREQ:OFFS` shifts `STAR/STOP/CENT` replies. `DISP:TRAC:Y:RPOS` takes 0–10
  and rounds; `LIN` keeps the trace in the level unit. `FREQ:CENT:STEP` refuses below 1 Hz; span full has no state and
  is not offered.
- **Marker functions.** `CALC:MARK1:COUN:FREQ?` with the counter off gets no reply (never send it); `AOFF` leaves the
  counter and noise states on, so restore with explicit `OFF`. The counter needs a signal ≥ 20 dB above the floor. The
  noise marker reads the pixel and four each side.
- **Network analyzer.** `SOUR:TG:POW` rounds to whole dB; with `AUTO OFF` the swept trace is the no-value sentinel
  (−3.4e38). `S11`/`S21` need a port the bench unit cannot select (refused); the S-parameter selection sets
  `MEAS:PORT`. `MEAS:MODE SCAL` is refused (`-221`). A `BAND` value outside the range can move the window
  (`BAND 0.5` shrank the span to 20 kHz). The window can move after a single measurement: the plugin reads the settings
  back after every write. The device's factory calibration is active (`CAL:MODE?` 0).

## 4. Schema

The schema follows `mode`; groups `frequency`, `amplitude`, `setup`, `position`, `markers` (web UI chips). `mode`,
`options`, `power_source`, `battery_percent`, `continuous`/`single_sweep` exist in both modes.

| Id | Type, unit | Range / choices | Tag | Set / read |
| --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `network_analyzer`, `other` (read only) | `device.mode` | `INST` |
| `sweep.start`, `.stop`, `.center`, `.span` | Hz | 0/9 kHz to highest; span 0 or ≥ 10 Hz | `spectrum.*` | §2c |
| `sweep.points` | int | 631 | `spectrum.points` | constant |
| `freq.offset` | Hz | ±100 GHz | | `FREQ:OFFS` |
| `sweep.center_step` | Hz | ≥ 1 Hz | | `FREQ:CENT:STEP` |
| `rbw`, `rbw.auto` | Hz, bool | 1-3-10 … 3 MHz, 200k, 5M | `spectrum.rbw` | `BAND` |
| `vbw`, `vbw.auto` | Hz, bool | 1 Hz … 3 MHz | `spectrum.vbw` | `BAND:VID` |
| `detector` | choice | `auto_peak`, `peak`, `neg_peak`, `sample`, `rms` | `spectrum.detector` | `DET` |
| `trace[1].mode`, `.average_count` | choice, 1–999 | `clear_write max_hold min_hold average` | `spectrum.trace_mode`, `.average_count` | `DISP:TRAC:MODE`, `SWE:COUN` |
| `unit.power` | choice | by axis unit (§3) | `spectrum.level_unit` | `UNIT:POW` |
| `ref_level`, `ref_level.offset` | level unit, dB | −120…30 dBm; ±200 | `spectrum.ref_level` | |
| `display.range`, `.scale`, `.ref_position` | dB, `log\|linear`, % | 1–150; 0–10 | `spectrum.display_range` | display only (no `shapes_data`) |
| `attenuation`, `.auto` | dB, bool | 0–40 step 5 | `spectrum.attenuation` | |
| `preamp` | bool | | `spectrum.preamp` | |
| `max_input_level` | dBm, read only | 20 or 30 | `device.max_input_level` | from attenuation |
| `sweep_time`, `.auto` | s, bool | to 1000 | `spectrum.sweep_time` | |
| `continuous`, `single_sweep` | bool, action | | `spectrum.continuous`, `.single_sweep` | |
| `trigger.source`, `.level`, `.slope` | choice, %, choice | `free_run external internal video`; 0–100; `rising falling` | `spectrum.trigger` | |
| `input_impedance`, `clock.source` | Ω, choice | 50/75; `internal external` | | |
| `correction.transducer[1\|2].state`, `.select`, `.unit` | bool, choice, text | catalog names | `correction.transducer` | |
| `gps.receiver`, `gps.correction` | bool; read only | | | |
| `position.latitude`, `.longitude`, `.altitude`, `.fix`, `.satellites` | read only | fix `none insufficient low medium high excellent` | `device.position` | no values without a fix |
| `options`, `power_source`, `battery_percent` | read only | | | |
| stream `spectrum` | `trace[1]` | | | |
| actions `frequency_counter`, `noise_marker`, `ndb_down` | | args `frequency`, `db`; results `frequency`, `noise`, `left_frequency`, `right_frequency`, `bandwidth` | | one sweep under marker 1 |

**Network analyzer mode** replaces the spectrum rows with: `sweep.start`, `.stop` (100 kHz…8 GHz), `sweep.points`,
`if_bandwidth` (`vna.if_bandwidth`, 1 Hz…3 MHz), `s_parameters.select` (`transmission`=S12, `reflection`=S22; a change
is a schema change), `generator.level` (−40…0 dBm, `generator.level`), `calibration.active` (read only:
`approximated`, `user`, `factory`), stream `s_parameters` with one complex channel. Every format (dB, SWR, group delay,
cable loss, …) is layer 2's ([measurement](../measurement.md#vna-formats)); the device's trace math is not offered.

## 5. Safety and tests

- **Safety** ([bench rules](../development/hardware_bench.md)): in `NAN` the tracking generator runs at the held level,
  tests keep it at or below −20 dBm and every fixture teardown switches back to `SAN`, where it is off. The FSH's
  calibration is never run or written. Tests restore the transducer state, trigger, impedance, reference and marker
  settings they change (a selected transducer stays selected, switched off).
- **Unit tests** `Fsh` (`rfbench_ut_fsh`, `plugins/fsh/tests/`) replay recordings of the hardware tests
  (`tests/data/<HardwareTest>[.<edit>].jsonl`; edits only add timeouts, cut unanswered `INST?` polls or script states
  the bench lacks, e.g. a GPS fix) and a scripted FSH for mode flows without a recording. Conformance:
  `rfbench_conformance_fsh`.
- **Hardware tests** `FshHardware` (`rfbench_hw_fsh`) need `RFBENCH_FSH_HOST`; advanced ones the setup
  `fsh_input_10db` (port 2 → 10 dB → port 1). That thru has a smooth dip of about −16 dB near 1562 MHz.
