# Plugin `siglent`: Siglent SSA3000X, SSA3000X Plus, SSA3000X-R and SVA1000X

The spectrum analyzer mode of all of them and the network analyzer mode of the SVA1000X.

**Not tested on an instrument.** The plugin follows the programming guides PG0703P_E02B (SSA3000X Plus, SSA3000X-R, SVA1000X) and
PG0703X_E04A (SSA3000X) and is tested against a fake that answers as they say (`plugins/siglent/tests/fake_siglent.hpp`). What the guides
leave open is listed in [open questions](#open-questions).

## Identity and connection

- SCPI over a raw TCP socket, port 5025, lines ending `\n`. A greeting before the first reply is skipped.
- Address: `siglent:<host>[:<port>][?record=<file>]`.
- `*IDN?` must answer `Siglent[ Technologies],<model>,<serial>,<firmware>` with a model `SSA3…` or `SVA1…`. Its third and fourth digit are the
  highest frequency in 100 MHz: SSA3032X 3.2 GHz, SVA1015X 1.5 GHz.
- Discovery asks only configured addresses for `*IDN?` (3 s to connect, 2 s for the reply); an open one is listed without asking.

## Commands

`transport::Scpi`. The guides have no `SYST:ERR?`, so a command is checked with `*ESR?` (query, device, execution and command error). One
query per line: the guides do not say that several may be joined.

| Command | Meaning |
| --- | --- |
| `*IDN?`, `SYST:OPT?`, `*CLS`, `*ESR?` | identity, options, errors |
| `INST?`, `INST SA`, `INST VNA` | mode; an instrument in another one (modulation analyzer, distance to fault, real time) is refused at open |
| `INIT:CONT OFF`, `INIT`, `*OPC?`, `ABOR` | one sweep, its end, its abort |
| `FORM ASC`, `TRAC:DATA? <1–4>` | the levels of a trace, in the unit shown |
| `CALC:PAR<n>:DEF`, `:SEL`, `CALC:PAR:COUN`, `CALC:FORM SCOM`, `CALC:DATA:FDAT?` | S-parameters as real and imaginary part |
| `*RST` | action `preset` |
| `FREQ:TUNE:IMM` | action `auto_tune` |

Every other setting is one row of the table in `plugins/siglent/src/settings.cpp`: id, command, form, range, tag.

**Never send:** `SYST:POW:OFF`, `SYST:REST`, `SYST:FDEF` (factory reset), `SYST:LKEY`, `SYST:COMM…`, `SYST:TIME`, `SYST:DATE`, `SYST:LANG`,
`SYST:PON:TYPE`, `SYST:PRES:TYPE`, `SYST:PRES:USER…:SAVE`; `MMEM…`; `CORR:CSET…:ADD`, `:DEL`, `:ALL:DEL`; `CORR:COLL…` other than queries (it
clears or replaces the calibration of the network analyzer).

## Open, read, write, close

- **Open changes nothing.** A query without a reply for 1 s is followed by `*IDN?`: what comes before the identity is the late reply, else the
  setting is left out of the schema and logged.
- A number is clamped to its range before it is sent; after a write everything is read back, and what differs is `coerced`.
- While a sweep runs the instrument answers nothing (`*OPC?` holds the queue). A write ends the sweep with `ABOR` and starts it again; a read
  answers with the values held.
- The front panel is looked at every 10 s between sweeps.
- When nobody watches, and at close, the traces of the network analyzer get their parameters and formats back, and `INIT:CONT ON` is sent if the
  instrument was sweeping continuously when it was opened.

## Spectrum analyzer

Stream `spectrum`: up to four traces with the points the instrument sends (751). Zero span has a time axis. Besides the settings of any
analyzer: `rbw.filter` (EMI: 200 Hz, 9 kHz, 120 kHz, 1 MHz), `average.type`, `sweep.type`, `sweep.rule`, `sweep.count` (sweeps one frame
takes), `quasi_peak.dwell`, `corrections` (the stored correction tables on or off), `audio.*`.

`trace[n].enabled` and `trace[n].mode` are both `TRAC<n>:MODE`; off is `BLANk`. Trace 1 is switched to clear/write for a sweep when it is
off. The tracking generator (`generator.output`, `.level`, `.offset`) exists where the instrument answers `OUTP?`.

## Network analyzer (SVA1000X)

Stream `s_parameters` with `s11`, `s21` or both (`s_parameters.select`), 101–751 points, from 100 kHz. The IF bandwidth is read-only. The
instrument holds the measured data in the format of its screen, so while RFBench measures, its traces 1 and 2 show S11 and S21 as Smith
charts. The numbers carry the calibration of the instrument, named by `calibration.active`; switch it off there before calibrating
in RFBench.

## Not offered

Modulation analysis, distance to fault, real time, markers, limit lines, trace math and the measurements of the instrument (RFBench has its
own), its normalization, port extension, frequency offset and the contents of its correction tables.

## Open questions

- Whether `*OPC?` waits for a sweep started by `INIT` with `INIT:CONT OFF`, for all sweeps of `SWE:COUN`, and whether `ABOR` is taken meanwhile.
- Whether max hold and the average go on over sweeps started one by one.
- The unit of `RLEV?` and `TRIG:VID:LEV?` when the selected one is not dBm; the guides say dBm.
- Whether `CALC:DATA:FDAT?` gives real and imaginary part in the format `SCOM`, and what it takes for S21.
- Whether the bandwidths go beyond 1 MHz on the SSA3000X-R.

To answer one on an instrument, start the server with `--log-level trace` or open the address with `?record=<file>`.

## Tests

`rfbench_ut_siglent` and `rfbench_conformance_siglent` run against the fake, `rfbench_fuzzer_siglent_reply` and
`rfbench_fuzzer_siglent_state` the parsers and a whole session.
