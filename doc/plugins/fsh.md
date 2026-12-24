# Plugin `fsh`: Rohde & Schwarz FSH4, FSH8, FSH13 and FSH20

The plugin implements the spectrum analyzer mode and the device settings, the minor settings and the device's own marker results (counter, noise, N dB down), the
tracking generator and the network analyzer mode — the remaining marker functions are layer 2's and the native measurements are not the plugin's. Facts marked
M1–M47 are measured on the bench with raw-SCPI probes and hardware tests, written into the place §5's measurement table names before the code relies on them.

## 1. Identity and connection

- SCPI over a raw TCP socket, port 5555, lines ending `\n`. Over USB the FSH is a network device (RNDIS) at `172.16.10.10`, so one TCP transport covers both.
- Address: `fsh:<host>[:<port>][?record=<file>]`, e.g. `fsh:192.168.11.117`. `parse_address` (device model §1) gives the locator `<host>[:<port>]`. `<host>` is a
  non-empty name or IPv4 address without `:`; `<port>` is decimal 1–65535, default 5555. An empty host, a second `:`, an empty, non-numeric or out-of-range port, or an
  option other than `record` is `Error{Code::invalid_argument}` naming the part. Pure function: `Result<FshLocator> parse_fsh_locator(std::string_view)`,
  `struct FshLocator { std::string host; std::uint16_t port; }`. `record=<file>` wraps the stream with `transport::record`.
- `*IDN?` answers `Rohde&Schwarz,FSH20,120655/030,V3.50` (bench unit): vendor, model, serial, firmware. Pure function
  `bool is_fsh_idn(std::string_view)`: exactly 4 comma-separated parts, the first `Rohde&Schwarz`, the second `FSH4`, `FSH8`, `FSH13` or `FSH20`.
- `*OPT?` answers `K40,K42,K43,K15,K16` on the bench unit (re-measured 2026-12-15, M29): K40 the remote control, K42 vector reflection and transmission measurements
  (the network analyzer mode), K43 the EMI receiver, K15/K16 the interference analyzer; the vector voltmeter K45 is not installed. Reported unchanged as `options`; the
  plugin decides no function by it — the instrument refuses what its options and state do not offer (M35).
- Bench unit: FSH20, serial `120655/030`, firmware `V3.50`, at `192.168.11.117` (LAN, VPN) and `172.16.10.10` (USB) ([bench rules](../development/hardware_bench.md)).
- Connecting: `TcpSocket::connect(host, port, 3 s)`; one connection per open device. The FSH accepts a second connection while one is open and answers `*IDN?` on it; the first connection keeps working (M5, measured); no part of the
  plugin connects to an address that has an open device.

### Discovery

`discover` lists configured addresses and FSHs on USB (device model §10). A LAN FSH is found only through a configured address.

1. Each `context.configured` entry of plugin `fsh` whose locator parses, in order. Entries with the same host (case-insensitive) and port (default applied) are one; the
   first spelling is listed. An entry in `context.open` is listed `Found{address, "R&S FSH", "", true}` without connecting. Any other: connect (timeout
   `min(3 s, time left until context.deadline)`), send `*IDN?`, read for at most `min(2 s, time left)`, close; nothing else is sent. An FSH reply lists
   `Found{address, "R&S <model>", <serial>, false}`; a refusal, timeout or other reply lists nothing and logs nothing.
2. Each `context.usb` entry with vendor 0x0aad and product `FSH4`, `FSH8`, `FSH13` or `FSH20` is listed
   `Found{"fsh:172.16.10.10", "R&S <product> on USB", "", in_use}` without connecting, unless step 1 listed host `172.16.10.10` port 5555; `in_use` when the address is in
   `context.open`.
3. After `context.deadline` the remaining entries are not tried. No port is probed, no address guessed.

## 2. Command protocol

- `transport::Scpi` with `ScpiDialect{"\n", "SYST:ERR?", ScpiErrors::queue, 5 s}`. `Scpi::command` writes a command, then reads the error queue until `0,"No error"`; a
  queue entry is `<code>,"<text>"`, e.g. `-222,"Data out of range;Span[0] out of range."`. `Scpi::query`
  discards unread input before it writes; `Scpi::command`'s error check discards before the error query.
- `Scpi`'s `is_aborted` is `current` with `stop_requested()` `close` or `cancel` (device model §4.1). A `pause` or `idle` waits for the reply in flight:
  an aborted query's reply arrives later and would become the next query's (bench 2026-12-14, the marker save query read `SAN`). In `open`, `read` and
  `write` an abort returns `Error{Code::cancelled}`; there only `close` occurs (device model §8). An aborted read leaves a written command written.
- Latency, measured on an earlier recording: `*ESR?` answers in 18–88 ms during a sweep, the first after `INIT` in 251 ms; a checked command takes 0.03–0.7 s. During a sweep of 10 s (M4, 669 polls): median 28 ms, 95th percentile 256 ms, maximum 815 ms, the first after `INIT` 364–495 ms; a settings query
  takes about 0.6 s and `INST?` 15–110 ms.
- The plugin sends only the commands below; `NoFshRecordingContainsAnUnlistedCommand` checks every recording.

| Command | Reply, meaning |
| --- | --- |
| `*IDN?`, `*OPT?` | §1 |
| `*CLS` | no reply; clears the event status, the questionable registers and the error queue |
| `INST?` | `SAN` spectrum analyzer, `NAN` network analyzer, other names |
| `INST SAN`, `INST NAN` | switches to the spectrum analyzer or the network analyzer; the instrument answers the old mode for a short while — under 0.5 s in the recordings, up to about 1 s on the bench 2026-12-15 (M31) — and is then deaf until the new mode answers; the switch takes 12–16 s in the recordings, 3.7–15.97 s on the bench (M31; §2b) |
| `INIT:CONT OFF`, `TRIG:SOUR <u>` | the single measurement's sweep state and the trigger source the user set (`<u>` one of the four names of §4); written when it starts (§2d) |
| `TRIG:SOUR <u>`, `TRIG:SLOP <s>`, `INP:IMP <n>`, `ROSC:SOUR <r>` | the trigger source (`IMM`, `EXT`, `INT`, `VID`), slope (`POS`, `NEG`), input impedance (`50`, `75`) and reference source (`INT`, `EXT`) writes of §2c; read back as fields 17–20 of the settings query |
| `FREQ:OFFS <n>`, `FREQ:CENT:STEP <n>` | Hz, 3 decimals; the frequency offset and the center step writes of §2c; read back as fields 23 and 27 of the settings query |
| `DISP:TRAC:Y:RPOS <n>`, `DISP:TRAC:Y:SPAC <m>`, `TRIG:LEV:VID <n>` | `%g`; the reference position (%, the device rounds it to whole numbers), the Y scale (`LOG` or `LIN`) and the video trigger level (%, 0–100) writes of §2c; read back as fields 24–26 of the settings query |
| `FREQ:MODE SWE` | the sweep mode the window parameters need; written when a window write starts (§2c) |
| `UNIT:POW <u>` | the level unit; `<u>` is one of the choices of `unit.power` (§4); read back as field 22 of the settings query |
| the settings query (below) | 27 values separated by `;` |
| `FREQ:SPAN <n>`, `FREQ:CENT <n>` | Hz, 3 decimals: `FREQ:SPAN 2000000.000` |
| `FREQ:STAR <n>`, `FREQ:STOP <n>` | Hz, 0 decimals; the network analyzer window writes (§2c); `FREQ:STAR` below 100 kHz is refused (`-222`, M36) |
| `BAND <n>`, `BAND:VID <n>` | Hz, 0 decimals: `BAND 30000` |
| `BAND:AUTO <b>`, `BAND:VID:AUTO <b>`, `INP:ATT:AUTO <b>`, `SWE:TIME:AUTO <b>`, `INP:GAIN:STAT <b>` | `<b>` is `ON` or `OFF` |
| `DISP:TRAC:MODE <m>`, `DET <d>` | `<m>`: `WRIT`, `MAXH`, `MINH`, `AVER`; `<d>`: `APE`, `POS`, `NEG`, `SAMP`, `RMS` |
| `DISP:TRAC:Y:RLEV <n>`, `DISP:TRAC:Y:RLEV:OFFS <n>`, `INP:ATT <n>`, `SWE:TIME <n>`; `SWE:COUN <n>` | `%g`; integer |
| `DISP:TRAC:Y <n>` | the display range in dB, `%g`; the FSH rounds it to whole dB and refuses a value outside 1–150 (`-222,"Data out of range;FsmScaleRangeManual[0] out of ..."`, bench 2026-12-11: 50.5 reads back 51) |
| `*CLS;:INIT;*OPC` | starts one measurement; no reply, not checked; `*ESR?` bit 0 is set at its end |
| `INIT:CONT ON` | the FSH sweeps by itself; sent by `acquire` at the start of a continuous watch; the watch's sweep state ends at the front panel's normal state — `INIT:CONT ON` at idle and close (§2d) |
| `*ESR?` | integer: bit 0 operation complete; `0x3C` query, device, execution or command error |
| `STAT:QUES?;:STAT:QUES:POW?` | two integers, e.g. `0;0`; a number outside 0..4294967295 is a device error |
| `STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?` | twelve values in one line, e.g. `0;0;-30;100.000000;DBM;0;0;1;IMM;POS;50.000000;INT`: the two flags, the reference level in the level unit, the display range in dB, the level unit, the three GPS state values, and the trigger source, slope, impedance and reference source; sent by the continuous status poll (§2d) |
| `TRAC:DATA? TRACE1` | 631 comma-separated levels in the selected level unit (§4) in `FORM ASC` (the single measurement); an IEEE block `#4` + 4 digits + 631 float32 little endian + `\n` in `FORM REAL,32` (the continuous watch, §2d) |
| `FORM REAL,32` | the trace format the continuous watch holds across its frames (§2d): written once when the watch starts reading traces and the instrument is not already in it; `FORM ASC` is written when the watch ends (idle, close) or a read is abandoned |
| `ABOR` | ends the running measurement |
| `SYST:POW:SOUR?`; `SYST:POW:STAT?` | `ADAP` or `BATT`; charge in percent, `99.1e+36` when none |
| `SYST:POS:GPS?`; `SYST:POS:GPS:CONN?`; `SYST:POS:GPS:CORR:FREQ?` | `0` or `1`, `0` or `1`, the correction factor: the receiver state, the connection to the GPS receiver and the frequency correction; the state read of §2b, one line with the `;:` separator, and three fields of the continuous status poll (§2d); all three answer in every probed receiver state (§3) |
| `SYST:POS:GPS ON`, `SYST:POS:GPS OFF` | switches the GPS receiver (R&S HA-Z240) on and off; the `gps.receiver` write (§2c); changes no RF state |
| `SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?` | six values in one line: the fix validity (`0` or `1`), latitude and longitude as `<sign><degrees>,<minutes>,<seconds>`, the altitude in m, the satellite count and the signal quality; the position read of §2b, sent only while the receiver is on and connected; quality as the manual's names, the bench answering the short `INS` without a fix (§3) |
| `MMEM:CDIR?` | the current directory, quoted: `"\Public"` (bench 2026-12-11) |
| `MMEM:CDIR '<dir>'` | changes the current directory; the plugin sends it only to `\Public\Transducers` and back to the directory `MMEM:CDIR?` read before it, in the same round trip as the catalog query (§2b) |
| `MMEM:CAT?` | in the Transducers directory: the two disk numbers, then 9 fields per file — name, extension, size, modification date (year, month, day) and time (hour, minute, second) (§3); 92 files on the bench: 83 `pritrd`, 4 `sectrd`, 5 `isotrd` |
| `CORR:TRAN<c>:SEL '<name>.<ext>'` | selects the transducer factor `<c>` (1 primary, 2 secondary) by file name, quoted (§3); a name that does not exist creates a new factor (K40) — the plugin sends only names from the catalog just read |
| `CORR:TRAN<c> ON`, `CORR:TRAN<c> OFF` | switches the factor on and off; a factor must be selected first (K40) |
| `CORR:TRAN<c>:SEL?` | `""` when no factor is selected, else the factor's label, quoted — the label need not be the file name (§3) |
| `CORR:TRAN<c>:STAT?` | `0` or `1`; **no reply when no factor is selected** — never sent in that state (§3) |
| `CORR:TRAN<c>:UNIT?` | the factor's unit by SCPI name (`DBVM`, `DBAM`, `DB`; §3); **no reply when no factor is selected** |
| `CALC:MARK1 ON`, `CALC:MARK1 OFF`, `CALC:MARK1:X <n>`, `CALC:MARK1:X?` | turns marker 1 on (`OFF`: only to restore a marker found off) and places it at the frequency `<n>` (Hz, 3 decimals); the marker result actions of §2c place marker 1 and switch its function on for one sweep |
| `CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?` | five values in one line, e.g. `0;0;0;0;3.000000` — the marker state, the counter, the noise marker and the N dB down states and the N dB distance; the save line a marker action reads before it changes anything and puts back after it (§2c, §3); it answers in every marker state |
| `CALC:MARK1:COUN ON`, `CALC:MARK1:COUN OFF`, `CALC:MARK1:COUN:FREQ?` | the frequency counter at marker 1; the count query gets **no reply while the counter is off** — the plugin never sends it in that state (§3) |
| `CALC:MARK1:FUNC:NOIS ON`, `CALC:MARK1:FUNC:NOIS OFF`, `CALC:MARK1:FUNC:NOIS:RES?` | the noise marker at marker 1; the result query answers the no-value sentinel `99.1e+36` while the noise marker is off (§3) |
| `CALC:MARK1:FUNC:NDBD <n>`, `CALC:MARK1:FUNC:NDBD:STAT ON`, `CALC:MARK1:FUNC:NDBD:STAT OFF`, `CALC:MARK1:FUNC:NDBD:FREQ?`, `CALC:MARK1:FUNC:NDBD:RES?` | the N dB down function: `<n>` sets the distance in dB and leaves the state at `0` (§3), `STAT ON` switches the function on; `FREQ?` answers the two crossings as `<f1>,<f2>` in Hz, `RES?` the bandwidth in Hz, each `99.1e+36` when the device finds no value (§3) |
| `MEAS:FUNC:SEL <s>` | selects the measured S-parameter, `<s>` `S12` (transmission, port 2 into port 1) or `S22` (reflection at port 2); the selection sets `MEAS:PORT?` (1 for `S12`, 2 for `S22`), and a `MEAS:PORT` write is never sent (M35) |
| `SOUR:TG:POW <n>` | the tracking generator level in dBm, `%g`; the instrument rounds it to whole dB (−23.5 reads back −24, M33); `SOUR:TG:ATT?` mirrors it (ATT = −POW) and is not sent |
| `SOUR:TG:AUTO ON` | keeps the tracking generator in its automatic state — on and tracking the sweep; the plugin writes it only when `SOUR:TG:AUTO?` answers that the generator does not track (§2d), because every write re-derives the window (M44, M46): with `AUTO` off the swept trace answers the no-value sentinel (M33), and `SOUR:TG:STAT?`/writes apply only there |
| `SOUR:TG:AUTO?` | answers `1` when the tracking generator tracks and `0` when it does not (M46); the plugin queries it when a network analyzer measurement or watch starts (§2d); in `SAN` no `SOUR:TG` query answers (M30) |
| `MEAS:FORM MPH` | the measurement format the network analyzer reads: `TRACE1` the magnitude in dB, `TRACE2` the phase in degrees (M34); the plugin writes it (unchecked) when a measurement or watch starts; `MEAS:MODE` is not written (`VECT` is what the bench holds; `SCAL` is refused in every order the probes tried, M34, M47; `VVMeter` needs the K45 that is not installed, M34) |
| `CAL:MODE?` | `0` no user calibration, `1` user calibration — field 10 of the network analyzer settings query; `CAL:STAT?` answers `NORM`/`APPR` after a sweep in the current settings, and the session log of 2026-12-15 has it answer ~10 s after a mode switch without one while probe 5's lines got no reply before a sweep (M38) — the plugin reads it after a measurement (§2d), the state in which it answers, matching the reply case-insensitively as a prefix of at least three letters of the manual's `NORMalized` or `APPRoximated` (the bench answers the short form, as `QUAL?` does, §3); no calibration command is ever sent (standing bench rule) |
| `TRAC:DATA? TRACE2` | in `NAN` with `MEAS:FORM MPH`: the 631 phases in degrees; with `MEAS:FORM MAGN` it gets no reply (M34) — the plugin reads the format it wrote |
| the network analyzer settings query (below) | 11 values separated by `;`; every field answers in `NAN` (M32) |
| `SYST:ERR?` | the error query of `Scpi::command` |

The settings query, fields numbered 1–27:

```
FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:Y?;:UNIT:POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?
```

Fields: 1 center Hz, 2 span Hz, 3 RBW Hz, 4 RBW auto, 5 VBW Hz, 6 VBW auto, 7 detector, 8 trace mode, 9 sweep count, 10 reference level in the level unit, 11 offset dB,
12 attenuation dB, 13 attenuation auto, 14 preamp, 15 sweep time s, 16 sweep time auto, 17 trigger source (`IMM`, `EXT`, `INT`, `VID`), 18 slope (`POS`, `NEG`), 19 impedance Ω,
20 reference (`INT`, `EXT`), 21 display range dB, 22 level unit (a name of the manual's list, §4), 23 frequency offset Hz, 24 reference position %, 25 Y scale (`LOG` or `LIN`),
26 video trigger level %, 27 center step Hz. Example (factory state for fields 1–22 measured on the bench 2026-12-11, fields 23–27 as
measured on the bench 2026-12-14):
`1000000000.000000;10000000.000000;100000.000000;0;1000.000000;0;RMS;WRIT;1;-40;0.000000;10.000000;0;0;0.250000;1;IMM;NEG;50.000000;INT;100.000000;DBM;0.000000;10.000000;LOG;50.000000;1000000.000000`. Numbers are plain decimals,
booleans `0` or `1`. Pure function `parse_fsh_settings` (`Result<FshSettings>`): another field count, a non-number in fields 1–6 and 9–16 or 19 or 21 or 23, 24, 26 or 27, or a name outside the lists (fields 7, 8, 17,
18, 20 — field 17 the manual's four sources — and 25, `LOG` or `LIN`) or outside the manual's unit list (field 22) is `Error{Code::device_error}` naming the reply. Fields 17–20 are the parameters
`trigger.source`, `trigger.slope`, `input_impedance` and `clock.source` (§4); fields 23–27 are `freq.offset`, `display.ref_position`, `display.scale`,
`trigger.level` and `sweep.center_step` (§4).

The network analyzer settings query, fields numbered 1–11:

```
FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?
```

Fields: 1 center Hz, 2 span Hz, 3 IF bandwidth Hz, 4 sweep time s, 5 sweep time auto, 6 sweep count, 7 trace mode (`WRIT`, `MAXH`, `MINH` or `AVER`), 8 the measured
S-parameter (`S12`, `S22`, and `S11`, `S21` on an instrument whose port allows them), 9 the tracking generator level in dBm, 10 the user calibration (`0` or `1`), 11 the
continuous sweep (`0` or `1`). Every field answers in `NAN` (M32); the queries that get no reply there — `BAND:VID?`, `INP:ATT:AUTO?`, `DISP:TRAC:Y:RLEV?`,
`DISP:TRAC:Y?`, `INP:GAIN:STAT?`, `TRIG:LEV:VID?`, the transducer selections, `SOUR:TG:STAT?` and `SOUR:TG:FREQ?` with `AUTO` on, and `CAL:STAT?`, which got no reply
before a sweep in the current settings in probe 5 (M38) — are not in it: one of them in a combined line drops its field and shifts the ones after it (M32). Pure function `parse_fsh_nan_settings` (`Result<FshNanSettings>`): another
field count, a non-number in fields 1–6, 9 or 11, a name outside the lists of fields 7 and 8, or a field 10 or 11 outside `0`/`1` is `Error{Code::device_error}`
naming the reply. Example (the bench 2026-12-15, assembled from the day's individual replies — the hardware test recording sends this line as one):
`1550000000.000000;2900000000.000000;10000.000000;0.363000;1;1;WRIT;S22;-40.000000;0;0`. Numbers are plain decimals, booleans `0` or `1`.

The continuous status poll of `NAN` is `STAT:QUES?;:STAT:QUES:POW?` followed by the eleven fields above — thirteen values in one line, every one of them answering in
`NAN`; pure function `Result<FshNanPoll> parse_fsh_nan_poll(std::string_view)`: the two flags — the same bits and the same refusals as §2d's `fsh_flags` — and the
eleven settings fields with the refusals of `parse_fsh_nan_settings`.

**Never send:** `*RST`, `SYST:PRES` (reset the setup); `SYST:COMM:*` (changes the
network address); any calibration command — the standing bench rule keeps the FSH's calibration never run or written: no `CALC:CALKit*` and no calibration start,
`CAL:MODE?` and `CAL:STAT?` are queries only; `MMEM` commands that store, load, copy or delete files (`MMEM:STOR`, `MMEM:LOAD`, `MMEM:COPY`, `MMEM:DEL`, …); any
`SOUR:TG` command but `SOUR:TG:POW <n>`, `SOUR:TG:AUTO ON` and the `SOUR:TG:AUTO?` query, which the plugin sends in the network analyzer mode (§2c, §2d); any `MEAS:PORT` write (the selection sets
the port and a write against it is refused, M35); any `INST` but `INST SAN` and `INST NAN`. This is policy; the sources do not list them. `INIT:CONT ON` is not on this
list: the continuous watch (§2d) sends it, and idle and close keep the front panel's normal state.

Any other `MMEM` command stays forbidden. The transducer read is allowed and scoped: its queries (`MMEM:CDIR?`, `MMEM:CAT?`, `SEL?`, `STAT?`,
`UNIT?`) are allowed by [hardware_bench.md](../development/hardware_bench.md) rule 8, and the two `MMEM:CDIR` writes are allowed — only to
`\Public\Transducers` and back to the directory `MMEM:CDIR?` read before it, in the same round trip as the catalog query (`MMEM:CDIR` changes the working
directory only, no file). `CORR:TRAN<c>:SEL` only with a file name from the catalog just read — never with any other text and never `SEL ''`, for a name
the FSH does not hold creates a new factor (K40). The `STAT?` and `UNIT?` queries are never sent while no factor is selected (§3): they get no reply in
that state and hang the connection.

## 2a. Models

Highest frequency: FSH4 3.6 GHz, FSH8 8 GHz, FSH13 13.6 GHz, FSH20 20 GHz; lowest center 9 kHz; 631 points per trace for every model. The plugin enforces none of these; the device refuses or clamps.

## 2b. Open and close

`Driver::open` parses the address, connects, wraps with `record` when asked and calls `Result<std::unique_ptr<device::Device>> open_fsh(std::unique_ptr<transport::Stream>
stream, device::Host &host, device::Progress &progress, FshOptions options = {})`, with `struct FshOptions { std::chrono::milliseconds status_interval{10000},
sweep_limit_floor{60000}, mode_switch_limit{18000}, reply_limit{5000}, poll_interval{20}, mode_reply_wait{1000}; }` (`reply_limit`: a reply or a trace not complete
after it is given up; `poll_interval`: the pause between two `*ESR?` polls and before a trace is asked again; `mode_reply_wait`: the wait for one `INST?` reply during a mode switch). Every wait of open checks `progress.stop_requested()` at least every 50 ms and returns `Error{Code::cancelled}`. Every error message of the plugin starts with `fsh: `; the messages quoted
below and in §2c–§2d leave it out.

Sequence (each a checked `Scpi::command` unless noted; a queue error fails open with `Error{Code::device_error}` carrying the `Scpi` message):

1. `*IDN?` (`Scpi::query`). Not an FSH: `Error{Code::unsupported}`, message `this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '<reply>' to *IDN?`; nothing more is sent.
2. `*OPT?` (query); `*CLS` (`Scpi::write`, not checked) — it clears the error queue, which belongs to the instrument and can
   hold an entry a stuck query of another program left behind (§3): the first checked command of the open would fail on a
   stale entry.
3. `INST?` (query). The open changes no state, the mode included: `SAN` and `NAN` are both accepted and the plugin's `mode` is the one the instrument holds; any other reply fails open with
   `Error{Code::device_error}`, message `the FSH is in the mode <reply>; write mode analyzer to return` (§2d). No `INST` command is sent.
4. No state-changing command besides the transducer catalog's directory writes (step 6,
   set and restored; device model §4): `INIT:CONT OFF`, `FORM ASC`, `FREQ:MODE SWE`, `TRIG:SOUR ` and `SOUR:TG:POW -40`
   stay out of the open; the operations that need them send them — the continuous watch writes `INIT:CONT ON` at its start
   and `FORM ASC` at its end (§2d), the single measurement writes `FORM ASC` (when the instrument is in `FORM REAL,32`),
   `INIT:CONT OFF` and `TRIG:SOUR <the source the user set>` before its `*CLS;:INIT;*OPC` (§2d), and a window write sends `FREQ:MODE SWE` before
   `FREQ:SPAN` and `FREQ:CENT` (§2c). The open resets no setting the instrument reports; no `UNIT:POW` is written: the open
   reads the level unit as field 22 of the settings query and the instrument keeps the unit it had.
5. The settings query of the mode — in `NAN` the network analyzer settings query (§2) — `SYST:POW:SOUR?` and `SYST:POW:STAT?` (queries). In `NAN` the open ends here: the mode answers no
   transducer and no GPS query (§3, M39), so steps 6 and 7 wait for the first entry into the analyzer mode, which reads them after the analyzer settings (a write of `mode`, the mode check or a read
   that finds the mode); the schema is the network analyzer's.
6. The transducer read (§3): `MMEM:CDIR?` (query — the directory the catalog read returns to); `MMEM:CDIR '\Public\Transducers'` (checked);
   `MMEM:CAT?` (query — the factor catalog, which the FSH answers on one line: the bench's 92 files arrived as a single reply, 2026-12-11; `Scpi::query`
   reads it); `MMEM:CDIR '<the directory of the first query>'` (checked, in the same round trip as the catalog query);
   `CORR:TRAN1:SEL?` and `CORR:TRAN2:SEL?` (one query each: a factor's label may hold the `;` that separates replies); then
   `CORR:TRAN<c>:STAT?;:CORR:TRAN<c>:UNIT?` for each selected transducer only, in one line (these two queries get no reply while no factor is
   selected and hang the connection — §3). Pure function `parse_fsh_transducer_catalog` (`Result<std::vector<FshTransducerFile>>`,
   `struct FshTransducerFile { std::string name; std::string extension; }`): a reply with fewer than two fields, a field count after the two disk
   numbers that is no multiple of nine, or a non-number size field is `Error{Code::device_error}` naming the reply. A checked command that fails, or a
   query with no reply or an unparseable reply, fails open with `Error{Code::device_error}` like the rest of open.
7. The GPS read: the state line `SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?` (query; pure function
   `Result<FshGpsState> parse_fsh_gps_state(std::string_view)`: another field count, or a number outside 0-1 in the
   first two fields or a non-number in the third, is `Error{Code::device_error}` naming the reply;
   `struct FshGpsState { bool receiver; bool connected; double correction; }`), then — while the receiver is on and
   connected — the position line (§2; pure function `Result<FshGpsPosition> parse_fsh_gps_position(std::string_view)`:
   another field count, a `VAL?` field outside 0-1, a coordinate of another shape than
   `<sign><degrees>,<minutes>,<seconds>` or with a non-number part, a non-number in the altitude or the
   satellite-count field, or a quality that matches none of the manual's
   names (§3) is `Error{Code::device_error}` naming the reply; `struct FshGpsPosition { bool valid;
   std::optional<double> latitude; std::optional<double> longitude; std::optional<double> altitude;
   std::optional<std::int64_t> satellites; std::string fix; }`, the coordinates in decimal degrees — `±(degrees +
   minutes/60 + seconds/3600)`, the sign optional per K40: none northern or eastern, `-` southern or western — and
   present only while the fix is valid, `fix` the choice id: `none` while `VAL?` is `0`, else the quality's id
   whatever the quality names it). Open reads the receiver state and, when it is on
   and connected, the position; it switches nothing, and the state line answers in every receiver state (§3),
   so no state of the receiver hangs the open.

After open: `Schema::device_label` is `R&S <model> (<firmware>)`, e.g. `R&S FSH20 (V3.50)`; `continuous` true; nothing pending; settings sequence 1; the
`correction.transducer[1|2].select` choices are the catalog's factor names (§3, §4). Other settings stay as
the FSH kept them between sessions (a recording opens at 433.92 MHz, span 2 MHz, RBW 30 kHz auto; another opens at the factory state);
the transducer selection and state persist between sessions too, and open reads them and leaves them (§3).

**Mode switch** (run by a write of `mode` = `analyzer` or `network_analyzer` when `INST?` does not answer the target; the open never runs it):

1. `progress.busy_until(now + mode_switch_limit, "switching to the <name>")` — `the spectrum analyzer` or `the network analyzer`.
2. Write `INST SAN` or `INST NAN`. Loop: write `INST?`, `Scpi::read_reply(min(1 s, time left))`. The target mode ends the loop; another reply waits
   `min(300 ms, time left)` and repeats; a timeout repeats at once. The FSH answers the old mode for a short while, then nothing until the new mode answers —
   under 0.5 s in the recordings, up to about 1 s on the bench 2026-12-15 (M31): 15.4 s after `INST SAN` in one recording, 12.2 s in
   another; 3.7–6.0 s into `NAN` and 10.6–15.97 s into `SAN`
   on the bench (M31; the 2026-12-18 probes read 15.72 and 15.97 s into `SAN`). Both recordings omit the unanswered polls.
3. After the target answers: wait 300 ms (a late `INST?` reply), `*CLS` checked (clears the errors the unanswered polls left),
   `progress.not_busy()`.
4. No target within `mode_switch_limit`: `progress.not_busy()`, `Error{Code::timeout}`, message `the FSH did not enter the mode SAN in time` or `… mode NAN in
   time` as the target is. An abort: `progress.not_busy()`, `Error{Code::cancelled}`.

The switch sends no generator command: the instrument keeps the generator level it holds. In `NAN` the tracking generator then runs at that level while a sweep runs (M33); the bench rules keep the level at or below −20 dBm in tests,
and the fixture's teardown switches the instrument back to `SAN` — it reopens, which changes nothing, and writes `mode` `analyzer` — where the generator is off.

The `Device` destructor writes `ABOR` (`Scpi::write`) when a measurement is pending (also `lost`), `FORM ASC` when the instrument is
in `FORM REAL,32` (§2d), and `INIT:CONT ON` when the FSH sweeps continuously (§2d) — each one the end of a running operation,
the front panel's normal state (device model §4) — else nothing; it reads nothing and ignores a failed write. The unit is not
among them: close leaves what the user chose, like every other setting. A single measurement leaves the instrument in single
sweep and the trigger source the user set; the next watch's start writes `INIT:CONT ON` again (§2d). The plugin carries no
parameter for `FREQ:MODE`, and `FREQ:MODE` prints no state to read back either; the settings query reads the trigger source,
slope, impedance and reference source as fields 17–20 (§4).

## 2c. Read, write, run

- A read that names `mode` — the read of every id and a targeted read of it — first reads `INST?` for it; a targeted read of other ids queries the device under the mode the plugin's copy holds. In `SAN` the read queries the settings query for the spectrum values, the two power queries, and the GPS state line for the `gps.*` and
  `position.*` ids with — while the receiver is on and connected — the position line (§2b step 7), after the transducer read on the read of every id and on its own for a targeted read of these ids. In `NAN` it queries the network analyzer
  settings query of §2 and the two power queries (they answer in every mode, M39); it sends no transducer or GPS query — the schema of the mode carries no ids for them (the transducer selections get no reply in `NAN`, M39). `continuous`, `options` and `sweep.points` come
  from the plugin's copy. The read of every id (the refresh and the read at the start of a watch) re-reads the transducer catalog and state of §2b step 6 in `SAN`; a read
  that names a `correction.transducer` id queries the state (`SEL?`, then `STAT?`/`UNIT?` for the selected transducers) and matches it against the catalog the
  open or the last refresh read, without a new catalog. A read that finds the instrument in another mode than the plugin's copy updates the copy, rebuilds the schema for it and reads the new mode's values; it leaves the change unreported, and the next `acquire` call's mode check (§2d) reports it — `changed` and `schema_changed` — so the runner re-emits the schema and the values whole. In single measurement a pending measurement stays pending; in continuous mode `read` first finishes a pending trace read and keeps its
  frame in `held` (§2d). `INST?` answering a third mode is `Error{Code::device_error}` with the message of §2d's mode check.
- Every `Device` method first reads an awaited reply (§2d) and keeps it for `acquire`: reading `*ESR?` clears the register, so a dropped reply loses the end.
- `write` applies the entries in the order below; results are in request order. Each entry is checked against the schema of the mode the
  write ends in (`check_change`, device model §4.2): `unknown parameter`, `read-only`, a wrong type, a number that is not finite, a value outside the choices; an id only
  the other mode's schema holds is `rejected` with `the <mode> mode does not offer it`. A `sweep.points` other than 631 has no command and is `coerced` to 631. A rejected
  entry carries the value the plugin holds. A
  refused command makes its entries `rejected` with the `Scpi::command` message (`'<command>': the instrument reports <entry>`). The write continues with the other
  entries and returns `Error` only for a transport failure.
- Order (mode first): (1) `mode`; (2) the transducers — for `c` = 1 then 2, `.select` before `.state` whatever the request
  order (the FSH needs the selection before the switch, K40); (3) `unit.power`; (4) `freq.offset`, `sweep.center_step` (no coupling between them; the commands follow
  the list); (5) the window; (6) `rbw.auto`, `rbw`; (7) `vbw.auto`, `vbw`; (8) `trace[1].mode`,
  `trace[1].average_count`, then `detector` (the trace mode couples the detector); (9) `attenuation.auto` = true; (10) `ref_level.offset`, `ref_level` (with automatic
  attenuation the level sets the attenuation), `display.range`, `display.scale`, `display.ref_position` (no coupling between them; the commands follow the list); (11)
  `attenuation.auto` = false, `attenuation`; (12) `preamp`; (13) `sweep_time.auto`, `sweep_time`; (14)
  `input_impedance`, `trigger.source`, `trigger.level`, `trigger.slope`, `clock.source` (no coupling between them; the commands follow the list); (15) `gps.receiver`: `SYST:POS:GPS ON` or `OFF`
  (checked), read back with the GPS state line and — while the receiver is on and connected — the position line, so
  the report carries the position the switch made available; (16) `continuous`:
  copy; `false` sends `INIT:CONT OFF` when the FSH sweeps continuously (unchecked, no read-back) and clears the `sweeping` state, `true` sends nothing — `acquire`
  starts the sweep (§2d). A write
  that sent settings commands while the FSH sweeps continuously stamps the time (a mode switch stamps too): the first frame after it waits one sweep time plus 100 ms (§2d).
- **The network analyzer mode.** The entries of a write in `NAN` apply in this order: (1) `mode` — the switch of §2b, then the network analyzer settings query reads
  the values back, and the window and the other entries below are planned from them; a write that carries `mode` = `analyzer` with other entries switches first and validates the other entries against the spectrum analyzer schema —
  an entry the target mode does not offer is `rejected` with `the <mode> mode does not offer it` and sends nothing for it; (2) `generator.level` — `SOUR:TG:POW <n>`
  (dBm; the instrument rounds to whole dB and the entry is `coerced` with the read-back, M33), sent before the window and the selection so that the new level holds
  before anything else restarts a sweep; (3) the window — `sweep.start` and `sweep.stop` in request order on the start and stop
  derived from fields 1–2 (center ∓ span/2) of the last settings query, the commands in the order that keeps the start below the stop at every point: `FREQ:STOP`
  first when the new start is not below the old stop, else `FREQ:STAR`; the plugin sends no `FREQ:SPAN` and no `FREQ:CENT`, moving the
  window with `FREQ:STAR`/`FREQ:STOP` alone; an entry that would leave the start above
  the stop is `coerced` with the written edge winning and the other edge moving to 10 Hz beyond it — the smallest span the FSH accepts in `NAN` (M36) — and the
  plugin sends the coerced window in the order above; `sweep.center` and `sweep.span` are not offered in `NAN` and their entries are `rejected`; (4) `if_bandwidth`
  — `BAND <n>` (Hz, 0 decimals); (5) `s_parameters.select` — `MEAS:FUNC:SEL S12|S22`; a select that changes the channel set is a schema change (`schema_changed`
  true, the stream's channels follow); (6) `continuous` — as in the spectrum analyzer mode. `sweep.points`, `options`, `power_source` and `battery_percent` are read-only or
  constant as in `SAN`; so is `calibration.active`, read-only. A write that sent a settings command ends with one network analyzer settings query (§2); a pending measurement is dropped by a `shapes_data`
  entry as in `SAN`. The marker result actions are the spectrum analyzer's: `run` of one in `NAN` answers `Error{Code::invalid_argument}` with `the device marker
  results need the analyzer mode` and sends nothing.
- **Unit.** `unit.power` sends `UNIT:POW <u>` with the choice's id, the manual's spelling (§4). The instrument converts the reference
  level to the new unit and keeps the number in it (bench 2026-12-11: −30 dBm reads back 76.99 dBµV, 7.071e-3 V, 1e-6 W and back to
  −30 dBm), so `changed` carries `ref_level` with the converted value and the sequence rises once. A write that applies a unit
  change is a schema change (`schema_changed` true; a write of the unit the instrument already holds changes nothing): the
  schema's `ref_level` unit string and the frame unit follow the selection (device model §5 Units).
- **Transducers.** `.select` sends `CORR:TRAN<c>:SEL '<id>'` with the id, the file name from the catalog the open or the last refresh read (§2b, §3); an id
  outside that transducer's list is `rejected` with the reason and sends nothing — the FSH creates a new factor for a name it does not hold (K40). `.state` sends
  `CORR:TRAN<c> ON|OFF`; a `.state` entry while no factor is selected is `rejected` and sends nothing: the plugin sends no transducer command in that state, for
  the instrument answers the state queries with an execution error there and hangs the connection (§3). After the commands, every transducer that received one is
  read back in one line — `STAT?` and `UNIT?` after a `.select` entry, `STAT?` after a `.state` entry (safe: a factor is selected then) — into the plugin's copy.
  The read-back of `.select` is the plugin's copy, the written file name: `SEL?` answers the factor's label, which need not be the file name (§3), so the device
  does not report the selection the way the schema carries it. The transducers come before `unit.power`: a field-strength factor switched on moves the axis to its
  unit (§3), so a unit written in the same request is the one the factor leaves the instrument in; a `unit.power` entry of such a write is checked against the
  manual's whole list, for the switch may move the axis and the instrument refuses what its final state does not accept (§3). A `CORR:TRAN` command is a settings command: a write that sent
  one ends with the one settings query of the read-back bullet, so the axis unit, the `ref_level` the factor shifted (M14) and the schema's choices follow it. A
  write that sent a transducer command is a schema change when the axis unit moved and the `unit.power` choices with it (§4); the sequence rises for the
  `shapes_data` values as for any other.
- **Trigger, impedance, reference.** `trigger.source` sends `TRIG:SOUR <name>` with the manual's spelling of the choice; the instrument accepts `IMM`, `EXT` and
  `INT` in the frequency domain and `VID` in zero span, and refuses `VID` elsewhere with `-221,"Settings conflict;TraceVideo not allowed..."` — the entry is
  `rejected` with that message, as any refused command (above). The schema offers `video` in every state although the instrument refuses it outside zero span: the
  FSH reports no per-state source list, and a span-dependent choice would make every zero-span switch a schema change; the device's own refusal reaches the user as
  the entry's message. `trigger.level` sends `TRIG:LEV:VID <n>` (`%g`), the video trigger threshold as a percentage of the reference level; the instrument accepts
  the write in every span and keeps the value, and refuses one outside 0–100 with `-222,"Data out of range;TriggerLevelPercent[0] out of ..."` — the entry is
  `rejected` with that message, and the level it acts under is the `video` source in zero span (§3, bench 2026-12-14). `trigger.slope` sends `TRIG:SLOP <POS|NEG>`; `input_impedance` sends
  `INP:IMP <n>` (`%g`) — 75 Ω assumes the RAZ matching pad and corrects the levels (§3), so the write is a `shapes_data` change: the sequence rises, a pending
  measurement is dropped and a held frame goes; `clock.source` sends `ROSC:SOUR <INT|EXT>` — with nothing on the Ext Ref input the instrument keeps measuring
  and reports no lock state (§3). All five are read back in the write's settings query (fields 17–20 and 26) and travel in the provenance of every frame (§2d Frame);
  `trigger.level` is a trigger parameter and `shapes_data` like the other four.
- **Pairs.** In each pair the auto entry's command precedes the value's: `…:AUTO OFF` then the value. A lone value sends only the value command; the FSH then switches
  the value's auto switch off (M1, measured for RBW, VBW, attenuation and sweep time). `BAND:AUTO OFF`, `BAND:VID:AUTO OFF`, `INP:ATT:AUTO OFF` and `SWE:TIME:AUTO OFF` are accepted.
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on (center, span) of the last settings query: `start` keeps the stop, `stop`
  keeps the start, `center` keeps the span, `span` keeps the center. A `sweep.start` or `sweep.stop` entry that would leave the span negative is `coerced`, not rejected:
  the written edge wins and the other edge moves toward it as closely as the smallest span the FSH accepts allows — 10 Hz (bench, 2026-12-11: `FREQ:STAR 444920000`
  with stop 434920000 reads back STAR 444920000, STOP 444920010, SPAN 10; `FREQ:STOP 434920000` with start 444920000
  reads back STAR 434919990, STOP 434920000) — and the entries of a coerced window write are `coerced` with the window
  the FSH holds, whatever the read-back equality of the read-back bullet below would say. A `sweep.span`
  entry with a negative span rejects every window entry (`the window must end above its start`) and sends no window
  command. Otherwise `FREQ:MODE SWE` (the sweep mode the window parameters need — the manual lists `FREQ:SPAN` under `SWEep`,
  and the plugin offers no time-domain mode), then `FREQ:SPAN` then `FREQ:CENT` are sent. `FREQ:SPAN` belongs to `sweep.span`, `FREQ:CENT` to `sweep.center`, both to
  `sweep.start` and `sweep.stop`; an entry is `rejected` when a command it belongs to is refused. Span 0 is zero span.
- **Frequency offset and center step.** `freq.offset` sends `FREQ:OFFS <n>` (Hz, 3 decimals) and `sweep.center_step`
  sends `FREQ:CENT:STEP <n>` (Hz, 3 decimals). The offset shifts the measurement window: with an offset set, the
  `FREQ:STAR?`, `FREQ:STOP?` and `FREQ:CENT?` replies all carry it (§3, bench 2026-12-14), so the plugin's window
  values and the frames' x axis follow the read-back center as always; a write of `FREQ:CENT X` with the offset set
  lands the measurement center at X, and a write that carries the offset and the window applies them in the §2c
  order. `freq.offset` is `shapes_data` — an external converter moves the measured frequencies — and its change
  raises the sequence. `sweep.center_step` is tuning state that shapes no data; the front panel's coupling
  `FREQ:CENT:STEP:LINK` (`DIVTen`, `OFF`) is not offered (§3). A value outside the device's range is `rejected`
  with the queue message and keeps the value it had (§3).
- **Display settings.** `display.scale` sends `DISP:TRAC:Y:SPAC <LOG|LIN>` with the manual's spelling, the choice
  validated against the two names; `display.ref_position` sends `DISP:TRAC:Y:RPOS <n>` (`%g`), and the device rounds
  it to whole numbers (§3). Neither shapes data: `TRAC:DATA?` returns the levels in the level unit under `LIN` too
  (bench 2026-12-14), and the plot's level axis reads `ref_level` and `display.range`, not these two (§3).
- **Mode.** `mode` = `analyzer`: `INST?`; `SAN` is `applied` with no command when the plugin's copy says `analyzer` too, anything else runs the mode switch (§2b). `mode` = `network_analyzer`: `INST?`;
  `NAN` is `applied` with no command when the copy says `network_analyzer` too, anything else runs the switch. An instrument that already answers the target mode while the copy says the other one
  is a mode change found: no `INST` command, the target mode's settings are read (with the transducers and the GPS state when they were never read, §2b), the schema is rebuilt and the write's report carries `schema_changed`. `other` is `rejected` with `only the analyzer and the network analyzer modes can be entered`
  and sends nothing. A write that carries `mode` with other entries switches first and validates the other entries against the target mode's schema — an entry
  the target mode does not offer is `rejected` with `the <mode> mode does not offer it` and sends nothing for it. A mode switch is a `shapes_data` change: the
  sequence rises and the write's report carries `schema_changed` (the schema is mode-dependent, §4). The switch comes before the rest of the write is planned: after it the target mode's settings query has
  replaced the copy, so the window edges and the other entries are planned from the target mode's values, and the `sweeping` state is cleared; the write's own settings read-back follows only when a command was sent.
- **Pending measurement.** A write with an entry of a `shapes_data` parameter first sends `ABOR`, then `*CLS`, both checked; the measurement is dropped (device model
  §4.2). `continuous` alone does not abort. In continuous mode there is no pending measurement: the write sends neither `ABOR` nor
  `*CLS` (the FSH restarts its own sweep with the new settings), and a frame held from a trace read in progress is dropped when the write changes a `shapes_data` value (§2d).
- **Read-back.** A write that sent a settings command (the unchecked `INIT:CONT` commands, `INST?` and an all-rejected write are none) ends with one settings query.
  A write of `gps.receiver` reads the GPS state line back (and the position line while the receiver is on and connected) after the transducer read-back: the switch is no
  settings command, so a write whose only entries are `gps.receiver` sends the command and the state line and no settings query, and a write that also sent a settings
  command reads the state line back before that write's settings query; the switch raises no sequence and drops no pending measurement. An entry whose read-back differs from the request is `coerced` with the
  read-back; numbers are equal when `|a − b| ≤ 1e-6 + 1e-9·|a|`. `changed` has every value that differs from the copy before the write. The settings sequence rises by
  one when the write sent a command for a `shapes_data` parameter or a `shapes_data` value changed; `schema_changed` is true when the write applied a `unit.power` change
  or a transducer command moved the axis unit and the `unit.power` choices with it (Transducers above), and false otherwise (the ranges are static — set from the model, not from the settings; the attenuation
  range does not depend on the preamp, M2).
- Off-step values (RBW 4 kHz, attenuation 7 dB) are sent as given (device model §4.2); the FSH rounds them (M2: RBW 4 kHz reads back 3 kHz, attenuation 7 dB reads back 5 dB, both `coerced`). A value out of the FSH's range is refused with
  a queue entry: span 30 GHz gives `-222,"Data out of range;Span[0] out of range."` (not clamped; the entry is `rejected`, `FREQ:CENT` is still applied), a manual sweep time of 0.01 s
  or less gives `-222,"Data out of range;SweepTime[0] out of range."` (M2, M3). With the preamp on, 40 dB attenuation is accepted.
- A settings query during a sweep leaves it running (read of all values 0.7 s into a sweep of 10 s, M7); a write that aborts it takes 1.3 s.
- `run("single_sweep")` sets `armed` and returns; any other action but the three below is `Error{Code::invalid_argument}`.
- **Marker result actions.** `frequency_counter`, `noise_marker` and `ndb_down` (device model §5) each run the
  sequence below, `long_running` and `cancellable`; the arguments are checked first: `frequency` a finite number and
  `db` (only `ndb_down`) a finite number, and a `frequency` argument while `sweep.span` is 0 answers
  `Error{Code::invalid_argument}` with `the marker actions need a frequency window` and sends nothing — in zero span
  `CALC:MARK1:X` takes seconds, not Hz, and the plugin does not convert (§3). The sequence: a trace read in progress is finished and kept in `held`
  and an awaited reply settled, as every call does; a pending single measurement is dropped (`ABOR`, then the pending
  state cleared, as a `shapes_data` write drops it); the save line (§2) is read into the five found values — the
  marker state, the counter, the noise and N dB down states and the N dB distance — and, when the marker is on, its
position (`CALC:MARK1:X?`); marker 1 is switched on and
  placed (`CALC:MARK1 ON`, `CALC:MARK1:X <n>`, Hz with 3 decimals); the action's function is switched on
  (`CALC:MARK1:COUN ON`, `CALC:MARK1:FUNC:NOIS ON`, or `CALC:MARK1:FUNC:NDBD <db>` and
  `CALC:MARK1:FUNC:NDBD:STAT ON` — the distance write alone leaves the state at `0`, §3); then one sweep
  synchronised to its end: `INIT:CONT OFF` when the `continuous` copy is true (unchecked), `*CLS;:INIT;*OPC`
  (unchecked), `*ESR?` polled in slices of at most 50 ms with `stop_requested()` checked between them, progress
  reported every 200 ms as `min(0.99, elapsed / T)` with `T = average_count × (sweep_time + 0.3 s)` from the copy and
  the limit `max(sweep_limit_floor, 2 × T)`; while the trigger source waits for a signal trigger the action reports
  "waiting for trigger" with no fraction and stays alive, as §2d does. The result queries then run — each one safe in
  the state the action just put the device in (§3): `CALC:MARK1:COUN:FREQ?` for the counter, whose first answer may be
  the no-value sentinel `99.1e+36` and is asked once more after 500 ms when it is (§3);
  `CALC:MARK1:FUNC:NOIS:RES?` for the noise marker; `CALC:MARK1:FUNC:NDBD:FREQ?` (the two crossings, comma-separated)
  and `CALC:MARK1:FUNC:NDBD:RES?` (the bandwidth) for N dB down. A sentinel answer carries `std::monostate`.
  The device goes back as the action found it: the marker state (and the position of a marker that was on), the three function states and the N dB distance to the
  saved values (five unchecked writes, six with a position — the N dB distance before its state, as the switch-on above, because the
  distance write leaves the state at `0`, §3; §2e), and `INIT:CONT ON` when the `continuous`
  copy was true (unchecked); a sweep that passes the limit sends `ABOR`, runs the same restore and returns
  `Error{Code::timeout}`, message `the measurement did not end in time`; a `cancel` or `close` during the sweep sends `ABOR`, runs the same restore and returns
  `Error{Code::cancelled}`. The results: `frequency_counter` answers `frequency` (Hz), `noise_marker` answers `noise`
  (the device's level unit per Hz, unit `""`), `ndb_down` answers `left_frequency`, `right_frequency` (Hz) and
  `bandwidth` (Hz).

## 2d. acquire

`acquire` works in two modes. With `continuous` true the FSH sweeps by itself (`INIT:CONT ON`) and every pass reads its newest trace (Continuous mode below). With
`continuous` false one measurement at a time is started with `*CLS;:INIT;*OPC` and its end polled with `*ESR?` (Single measurement below); `single_sweep` arms the
single measurement — in continuous mode the armed flag changes nothing. With nothing pending and neither `continuous` nor `armed` a call checks the mode and
returns `Ok` without measuring. Both modes check the mode once per call when nothing is pending and poll the status when
`status_interval` has passed since `last_status` (set at the end of open); every wait checks `stop_requested()` at least every 50 ms.

**Mode check** (every call of both modes): `INST?`, once per call. In single measurement it runs at the start of the call when nothing is pending; in continuous mode it runs at
the start of the call or — when the call begins with a pending `trace` read — at the start of the next pass, after the delivered frame and before that pass's
status poll or query; a pass that ends on a stop reason does not run it. `SAN` runs the spectrum analyzer flow below, `NAN` the network analyzer flow of §2d's
last section. A change of the mode copy goes to `sink.changed({mode})` with the sequence raised (the mode is `shapes_data`) and — because the schema is
mode-dependent — to `sink.schema_changed()`, and the call runs the flow of the new mode. The copy's new mode's settings are read and the schema rebuilt from them before `sink.schema_changed()`, so the `schema()` the runner reads next, the frame's channel and its provenance are the new mode's;
the `sweeping` state is cleared (the next watch writes `INIT:CONT ON`). A call that hands over to the other mode's flow has asked `INST?` already and does not ask again. A mode a read synced and left unreported (§2c) is reported the
same way by this call, so the runner re-emits the schema and the values whole. A third mode: `sink.changed({mode})` when it is first seen, then
`Error{Code::device_error}`, message `the FSH is in the mode <reply>; write mode analyzer to return`.

**Transducers and the polls.** No status poll sends a transducer query. A front-panel transducer change that moves the axis — a field-strength factor
switched on or off (§3) — reaches the schema through the `UNIT:POW?` the poll already reads, and the `unit.power` choices follow the axis unit (§4); a change
that does not move the axis (a selection swap, a `dB` factor switched on) is seen by the next `read({})`, the read at the start of a watch and the Refresh
button (§2c).

### Continuous mode

State: `sweeping` (the `INIT:CONT ON` of this watch is in effect), `real32` (the instrument is in `FORM REAL,32`; the watch holds the format across its frames; it is false after every `FORM ASC` the plugin sends, the network analyzer flow's included),
`stamp` (when the last stamping command went: the `INIT:CONT ON`, or a write that sent settings,
§2c), `trace` (a `TRAC:DATA? TRACE1` query written whose reply is not yet complete: the bytes read so far, and the window, sequence and provenance the
frame carries), `held` (a frame finished from a pending `trace` read by `read`, `write` or `run`; the next `acquire`, in either mode, delivers it before its own
work), `last_flags` (the flags of the last status poll; false before the first). No query is written while one is awaited.

`acquire(sink)` sets `current`, takes a pending trace read first, then loops. It checks `stop_requested()` at the top of every pass, after every slice and every
sleep (at most 50 ms apart), as the single measurement does.

1. **Status.** When due: `STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?`
   (`Scpi::query`, one round trip), read into `last_flags`, into the copies of `ref_level`, `display.range`, the unit, the trigger source, the slope, the impedance and
   the reference source, and into the GPS copy — pure function
   `Result<FshPoll> parse_fsh_poll(std::string_view)`: another field count, a non-number in one of the eight numbers (fields 1–4, 6–8 and 11), a number outside 0-1 in the two GPS state fields (6 and 7), a
   name outside the manual's unit list in field 5 or a name outside the lists of §4 in fields 9, 10 and 12 is
   `Error{Code::device_error}` naming the reply. While the receiver is on and connected the position line (§2b
   step 7) follows in the same poll, one extra round trip; otherwise no position query is sent. Values that
   differ from the copy go to `sink.changed(values, sequence)`, the sequence raised first when one is `shapes_data`, so a
   change made on the front panel reaches the plot; the GPS and position values are no `shapes_data` and travel without raising the sequence. A `unit.power` the poll reads changed rebuilds the schema and calls `sink.schema_changed()`
   (device model §4.3). The frames delivered until the next poll carry the flags — a frame's flags
   are `last_flags` at its delivery, not a snapshot at its query. The other settings and
   power queries are not repeated while watching: the plugin's copy is current after open and every write, and a change made on the front panel is seen by `read`
   (the read at the start of a watch, a refresh).
2. **Start.** When not `sweeping`: write `INIT:CONT ON` (unchecked), set `sweeping` and `stamp`.
3. **Wait.** Until one sweep time + 100 ms has passed since `stamp`, so the frame belongs to the settings of the last write (the FSH restarts its sweep itself after
   a write, §2c): sleep in slices of at most 50 ms, checking `stop_requested()` between them, and report progress every 200 ms, `min(0.99, elapsed / (sweep time +
   100 ms))`, "sweep". **When the trigger source is `external` or `video` the FSH does not sweep but waits for its trigger** (the bench has nothing on the trigger
   input): the watch writes no query — `TRAC:DATA? TRACE1` answers the empty block `#10` in `FORM REAL,32` and an empty line or nothing in `FORM ASC`, never a valid
   trace (bench 2026-12-13, §3) — reports "waiting for trigger" with no fraction every 200 ms, checks `stop_requested()` at most every 50 ms and returns to the top
   of the loop when the next status poll is due; the poll reads the source into the copy, so a change to `free_run` or `internal` (a write or the front panel)
   resumes this step's normal wait at the next pass. While the source stays `external` or `video` the watch delivers no frame: in continuous mode the end of a sweep
   cannot be synchronized (K40), so the watch cannot see the trigger's sweep. Device model §4.5 ends the call of a device that waits for a trigger while it stays
   responsive and lets the runner pace it; this wait keeps the call alive instead — the 200 ms reports are the watchdog's heartbeat, the stop is checked at most
   every 50 ms, and the wait is bounded only by the user (cancel, close, the watch's stop).
4. **Read.** When the instrument is not in `FORM REAL,32`, write it (unchecked) — the watch holds the format across its frames, one `FORM` per watch, not per frame
   (bench 2026-12-11: the FSH answers `FORM REAL,32;TRAC:DATA? TRACE1` in a median 98 ms and a bare `TRAC:DATA? TRACE1` in a median 55 ms, the whole reply
   arriving in one segment ~50–90 ms after the query); then write `TRAC:DATA? TRACE1`
   (unchecked). The reply is an IEEE definite-length block: `#4`, four digits giving the byte count (631 × 4 = 2524),
   the 631 levels as float32 little endian, `\n`. The block is read from the stream directly — not through `Scpi::read_reply`, which strips a trailing CR the binary
   data may end with — in slices of at most 50 ms, checking `stop_requested()` between them, until the buffer holds the block the header names plus its `\n`. A reply
   unread 5 s after its query: the partial reply is discarded (`discard_input`), `trace` is cleared (the query is abandoned),
   the plugin writes `FORM ASC` (best effort, so the instrument does not stay in `REAL,32`) and the call returns `Error{Code::timeout}`; the next call starts a new query. Pure
   function `Result<std::vector<float>> parse_fsh_real32_trace(std::string_view)`: another header, a byte count other than 2524, or a reply that is not 2531 bytes is
   `Error{Code::device_error}` naming it. The device answers a degenerate block while its trace is not ready: right after `INIT:CONT ON` or a settings write it
   answers the empty block `#10` for a few hundred ms at short sweep times, and a partial block — a valid header naming fewer than 631 points — while the trace
   register is still filling (both bench, 2026-12-11), so such a block is discarded and the query asked again — the bare query, the format still holds — within the
   5 s limit of the attempt; the frame is delivered when a valid block arrives, a block still short at the limit is `Error{Code::timeout}`, and any other invalid reply is the device error at once. The instrument stays in `REAL,32` when the read ends with a valid block; `FORM ASC`
   (unchecked) follows an abandoned read, the end of the watch (`idle`, `close`, §2d's Stop below) and the start of a single measurement, so the instrument never
   stays in `REAL,32` for an ASCII query.
5. **Deliver.** The frame: `time_start` and `time` both the host time when the block was
   complete (the FSH reports neither); `x` from the window the query was written under (zero span: `Grid{0, sweep_time, 631}` in `s`, M3); the sequence and the
   provenance from the plugin's copy at the query; `uncalibrated` and `overload` from `last_flags`; no `device_sweep_count`; `complete` true, `gap` false, `info`
   empty. A read returns the FSH's newest trace: when the reads run faster than the sweeps, consecutive frames can hold the same trace.
6. **Loop.** The next pass reads again (step 3 has passed by then); a pass that ends on a stop reason leaves a pending trace read as it is.

Stop: `close` returns `Error{Code::cancelled}` at once. `idle` returns `Ok` at once, writing `FORM ASC` when the instrument is in `FORM REAL,32` and `INIT:CONT ON`
when `sweeping`, clearing both (unchecked; a failed write is ignored, as the destructor's): the watch is over, and its sweep state ends at the
front panel's normal state (device model §4) — the next `acquire` writes `INIT:CONT ON` again and stamps, so its first frame waits
one sweep time + 100 ms as after a write. The destructor writes `FORM ASC` when
the instrument is in `FORM REAL,32` and `INIT:CONT ON` when `sweeping` (the close path). A command-pause leaves the sweep running: the queued write's settings restart it and stamp (§2c), and the resumed `acquire`
continues without a new `INIT:CONT ON`.
A trace query that timed out does not stay (step 4); a trace query whose reply was only partly read stays pending: the next `acquire` finishes the block and
delivers its frame; `read`, `write` and `run` finish the block first — their queries would otherwise overtake it on the stream — and keep the finished frame in
`held` for the next `acquire`; a write that changes a `shapes_data` value drops `held` (§2c).

### Single measurement

State: `pending` (start times, settings sequence, window and provenance at the start, estimate `T`, whether the trigger source waits for a signal trigger; stage `polling` or `lost`), `awaiting` (one query written, its reply
unread: `*ESR?`, `STAT:QUES?;:STAT:QUES:POW?` or `TRAC:DATA? TRACE1`, plus a kept reply), `armed`. These queries are written with
`Scpi::write`; their replies are read with `Scpi::read_reply` slices of at most 50 ms. No query is written while one is awaited. A reply unread 5 s after its query:
`Error{Code::timeout}`, the reply is abandoned; the measurement is `lost` when that reply was `*ESR?`'s, else (`STAT:QUES?` or `TRAC:DATA?`, whose `*ESR?` bit 0 was already read
and cleared) the measurement ends: `pending` is cleared and the next call starts a new one.

`acquire(sink)` sets `current`, takes a kept or awaited reply first, then loops. It checks `stop_requested()` at the top of every pass, after every slice and every
sleep (at most 50 ms apart):

1. **Status.** Nothing pending and `status_interval` passed since `last_status`: the mode check (not repeated in this call), then the settings query, `SYST:POW:SOUR?`,
   `SYST:POW:STAT?` and the GPS state line with — while the receiver is on and connected — the position line (§2b step 7); values that differ from the copy go to
   `sink.changed(values, sequence)`, the sequence raised first when one is `shapes_data`. A `unit.power` the
   settings query reads changed is a schema change too: `sink.schema_changed()` follows the `changed` (device model §4.3).
2. **Start.** Nothing pending and `armed`: write `FORM ASC` when the instrument is in `FORM REAL,32` (the measurement reads
   its trace in ASCII), then `INIT:CONT OFF` and `TRIG:SOUR <the source the user set>` — the sweep state and the trigger source the measurement runs under: in
   continuous sweep mode the overall measurement never ends and the `*ESR?` poll never completes, and the plugin honours the user's `trigger.source` instead of
   forcing an immediate one (a measurement under `external` or `video` waits for its trigger, steps 4 and 5) — then `*CLS;:INIT;*OPC`; record `time_start` (system
   clock) and the steady start, and whether the source waits for a trigger; clear `armed`; copy window,
   sequence and provenance. The start writes are unchecked, as `INIT:CONT OFF` is: a source the instrument refuses in its current state — a `video` copy outside
   zero span — leaves the source the instrument holds in place, the measurement runs under it, and the refused command's queue entry stands until the `*CLS` of
   `*CLS;:INIT;*OPC` clears it; the refusal reaches the user where it is asked for, the write of §2c. `T = average_count × (sweep_time + 0.3 s)` from the copy (4 sweeps of 0.02 s took 1.25 s). Measured durations from `INIT` to the trace (M6): count 1 at 0.02 s
   1.24 s; count 4 at 0.02 s 1.84 s; zero span at 0.1 s 0.72 s; count 1 at 10 s 10.75 s. `T` underestimates short measurements by about 1 s; it only scales the progress and the limit (step 5).
   Not armed: return `Ok`.
3. **Poll.** Write `*ESR?`. A reply with `bits & 0x3C`: `Scpi::check_errors`, drop the measurement, `Error{Code::device_error}` naming the status. Bit 0: step 6. Else
   sleep 20 ms and poll again.
4. **Progress.** `progress.report(min(0.99, elapsed / T), "sweep")` at the start and every 200 ms; while the measurement waits for a signal trigger (`external` or
   `video`) it reports `progress.report(NaN, "waiting for trigger")` at the same rate — no fraction is known — and the call stays alive through the wait as the
   continuous watch does (§2d step 3): the reports are the watchdog's heartbeat and the stop is checked at most every 50 ms. The FSH answers during a sweep and while it waits (§3), so `acquire` never calls `busy_until`
   (device model §4.5).
5. **Limit.** Older than `max(sweep_limit_floor, 2 × T)`: the measurement is `lost`, `Error{Code::timeout}`, no `ABOR` (device model §4.5). The limit does not run
   while the measurement waits for a signal trigger: the wait for the trigger is bounded only by the user (cancel, close, the watch's stop). The next call polls `*ESR?`
   with `Scpi::query` (it discards a late reply) until bit 0, reporting as step 4, reads no trace and starts a new measurement.
6. **Complete.** `STAT:QUES?;:STAT:QUES:POW?` (flags), then `TRAC:DATA? TRACE1`: 631 numbers, else `Error{Code::device_error}` naming the reply.
7. **Deliver.** `sink.frame(...)`, clear `pending`; the next pass starts the next measurement or stops.

Stop reasons: `close` returns `Error{Code::cancelled}` at once; `pause` and `idle` return `Ok` at once, leaving the measurement pending and its reply awaited; the next
call continues without a second `INIT`.

### The network analyzer flow

With `mode` `network_analyzer` the watch and the measurement run as in the spectrum analyzer mode — the status read when due (the watch: the 13-value poll below; the
measurement: the settings query and the two power queries), `continuous` the sweep state (`INIT:CONT ON`
at the watch's start, the wait of one sweep time + 100 ms, the `stamp`), one measurement at a time otherwise — with the network analyzer's commands and frame:

- The setup the flow needs, written unchecked when the watch starts or the measurement starts: `FORM ASC`, the tracking generator's automatic state — `SOUR:TG:AUTO?` is
  queried (`1` tracks, `0` does not, M46) and `SOUR:TG:AUTO ON` written only when it does not (with `AUTO` off the swept trace answers the no-value sentinel, M33);
  that write re-derives the window (M44), so the user's window goes back after it (`FREQ:STAR`, `FREQ:STOP` from the settings copy) and the settings query reads back
  what the device holds: the measurement runs under the window the user set and the frame carries the window the device holds (M46). Then `MEAS:FORM MPH` (magnitude
  and phase in one measurement, M34) and, for the measurement, `INIT:CONT OFF`. The measurement answers its trace in ASCII then, as the spectrum measurement does. It runs under the trigger source the instrument holds — the
  schema of the mode carries no trigger parameter and no `NAN` line reads `TRIG:SOUR?`, so §2d's wait-for-a-trigger rule, keyed on the `trigger.source` copy the
  spectrum reads keep, is the spectrum analyzer's. The bench holds `IMM` (§3).
- The status poll (the watch): `STAT:QUES?;:STAT:QUES:POW?` and the 11 fields of the network analyzer settings query in one line — 13 values (§2). The flags go to `last_flags`,
  the settings to the plugin's copy and, when they differ, to `sink.changed` with the sequence raised for the `shapes_data` ones. A front-panel change of
  `MEAS:FUNC:SEL` changes the channel set: the schema rebuilds and `sink.schema_changed()` follows, as a unit change does in `SAN`.
- The frame: `TRAC:DATA? TRACE1` (the 631 magnitudes in dB) then `TRAC:DATA? TRACE2` (the 631 phases in degrees), both parsed by `parse_fsh_trace`; an empty or short reply is
  the trace register not filled yet after `INIT:CONT ON` or a settings change (M42, M43) — the watch asks again within the 5 s reply limit, as the spectrum watch's step 4 does;
  when `TRACE2` comes back short the magnitudes go with it and both are asked again, so one frame's two traces come from one fill of the register;
  a value with |v| above 1e37 — the no-value sentinel (M33) — is `Error{Code::device_error}` naming it. The channel is the selection's: `s12` or `s22`, the data
  `std::polar(10^(magnitude/20), phase·π/180)` per point — the complex linear S-parameter of device model §5, unit `""` — and `x` the window at the start
  (`Grid{center − span/2, center + span/2, 631}` in Hz; a zero span from the front panel: `Grid{0, sweep_time, 631}` in s, as in `SAN`). The stream is `s_parameters`.
  After a measurement's end the plugin reads `CAL:STAT?` (the state in which it answers, M38) into its copy of the calibration state; `calibration.active` follows the two
  queries (§4), and a change of it goes to `sink.changed` with the sequence raised (it is `shapes_data`) like any other changed value.
- The provenance carries every `shapes_data` value of the start as in `SAN`; `uncalibrated` and `overload` the flags.
- The waits, the progress reports, the limit and the stop reasons are the spectrum analyzer's (§2d): the reports every 200 ms, the stop checked at most every 50 ms,
  `T = the sweep count (field 6 of the network analyzer settings query) × (sweep_time + 0.3 s)` and the limit
  `max(sweep_limit_floor, 2 × T)` in the measurement.

**Flags** (pure function `Result<FshFlags> fsh_flags(std::string_view)`; the trace and the charge have `parse_fsh_trace` and `parse_fsh_charge`): `uncalibrated` when the first number has bit 10 (UNCAL) or bit 4 (temperature)
set; `overload` when the second has bit 2 (IF overload). In continuous mode the flags come from the status poll (step 1), false before the first.

**Frame** (stream `spectrum`, channel `trace[1]`): `x` is `Grid{center − span/2, center + span/2, 631}` in `Hz` from the window at the start (zero span:
`Grid{0, sweep_time, 631}` in `s`, M3 — the device model §6 definition); 631 `float` in the selected level unit, the channel's `unit` carrying its symbol (the FSH returns
the trace in the unit of `UNIT:POW`, K40 `TRAC:DATA?`; M12); `time_start` at the `INIT` write, `time` when bit 0 was seen; the sequence at the start; no
`device_sweep_count`; `provenance` every `shapes_data` parameter as read back before the start — `unit.power`, the trigger source, the slope, the impedance and the reference source among them — and the five `device.position` values with
the position the plugin's copy holds at the start (no value while no fix is valid, device model §6.2); `complete` true, `gap` false, `info` empty. In continuous mode
`time_start` and `time` are both the read time and `x`, the sequence and the provenance follow §2d step 5. In `max_hold`, `min_hold`
and `average` one `INIT` runs `average_count` sweeps and gives one frame.

## 2e. Commands per frame and per write

Measured on the bench through `rfb serve --log-level trace`; FSH20 V3.50 over the VPN (~40 ms per query idle, ~50 ms while sweeping), standard write, sweep time 0.02 s.

| | Commands |
| --- | --- |
| Per frame, continuous | `TRAC:DATA? TRACE1` with the watch holding `FORM REAL,32`: 1 write, 1 round trip (median 53–67 ms on the bench) per frame, `FORM REAL,32` once per watch; measured 17.9–18.9 frames/s on the bench |
| Per frame, single measurement | `*CLS;:INIT;*OPC` + 4–5 × `*ESR?` + `STAT:QUES?;:STAT:QUES:POW?` + `TRAC:DATA? TRACE1` in ASCII: 7–8 writes, 6–7 round trips, ~1.05 s per frame |
| Per status poll | continuous: `STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?`, 1 round trip, twelve values; single: the settings query, the power queries and the GPS state line, 4 round trips; while the receiver is on and connected the position line adds 1 round trip and six queries in both modes; no poll reads a transducer query (§2d); the `INST?` mode check runs once per call |
| Per open and per `read({})` | the open's settings and power queries; the read's settings query + `INST?` + power queries; plus the transducer read of §2b step 6 at open and at the read of every id: the catalog (`MMEM:CDIR?`, `MMEM:CDIR`, `MMEM:CAT?`, `MMEM:CDIR`: 4 round trips) + `SEL?` ×2 + one state line when a factor is selected (§2c, §3); plus the GPS state line (§2b step 7) at open and at every read, 1 round trip, and the position line while the receiver is on and connected; the open sends no state-changing command besides the mode switch and the transducer catalog's directory writes (§2b) |
| Per write | the settings commands (one checked round trip each) + one settings query read-back; a `continuous` false write while sweeping adds `INIT:CONT OFF` (1 unchecked write, no read-back); a write that sent settings commands while sweeping stamps the time (§2c); a transducer write adds its `CORR:TRAN` commands and one read-back line (§2c); a write of `input_impedance`, `trigger.source`, `trigger.slope`, `clock.source`, `freq.offset`, `sweep.center_step`, `display.scale`, `display.ref_position` or `trigger.level` adds its command (1 checked round trip each) and the settings read-back (§2c); a `gps.receiver` write adds `SYST:POS:GPS ON\|OFF` (1 checked round trip) and the GPS state line read-back, the position line while the receiver is on and connected (§2c) |
| Per marker result action | the save line (1 round trip), marker on and placed (2 checked round trips), the function on (1–2 checked), `INIT:CONT OFF` when continuous (unchecked), `*CLS;:INIT;*OPC` (unchecked), `*ESR?` polls until bit 0, the result queries (1–3, the counter asked once more after 500 ms on the sentinel) and the restore writes (5 unchecked) (§2c) |

The continuous status poll reads `;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?` with the flags (one round trip, twelve values), the
settings query reads the five minor settings as its fields 23–27 along with `DISP:TRAC:Y?` and `UNIT:POW?` as fields 21 and 22 (one round trip, 27 values); neither adds a command per
frame. The five minor settings are not in the continuous status poll: a front-panel change of one is seen by the next
`read({})`, the read at the start of a watch and the Refresh button, as a front-panel window change is (§2d); the
single-measurement poll reads the settings query, so it carries them as fields 23–27. The GPS state line costs one round trip per poll, per open and per read, and the position line one more only while the receiver is on and connected (§2d).

In `NAN`, the once-per-call `INST?` mode check runs as in `SAN`: per frame, continuous — the 13-value status poll when due plus `TRAC:DATA? TRACE1` and `TRAC:DATA? TRACE2` (2 round trips); single measurement — the
when-due network analyzer settings query and the two power queries at the call's start, the setup (`FORM ASC`, the `SOUR:TG:AUTO?` query, then `SOUR:TG:AUTO ON` only when the generator does not track — after that write the
`FREQ:STAR`/`FREQ:STOP` window writes and the settings read-back of §2d — `MEAS:FORM MPH`, `INIT:CONT OFF`), `*CLS;:INIT;*OPC`,
the `*ESR?` polls, the flags line, `CAL:STAT?`, `TRAC:DATA? TRACE1`
and `TRAC:DATA? TRACE2`. Per write: the entries' commands and one network analyzer settings query read-back.

## 3. Quirks

- **Settings persist between sessions** (§2b). The sweep time is coupled: 0.25 s at span 10 MHz with RBW 100 kHz, 0.02 s at 2 MHz with RBW 30 kHz; in auto the sweep time reaches 0.02 s (M3: 0.02 s in auto at 2 and 2.5 MHz with RBW 30 kHz, 0.022 s at 4 MHz; manual 0.01 s is refused, 0.1 s is accepted in zero span).
- **Maximum input level.** `max_input_level` is the R&S FSH data sheet's (v32.00, 5214.0482.22) "Maximum permissible input level", CW RF power: +30 dBm when the RF attenuation is 10 dB or more, +20 dBm below 10 dB. It follows the attenuation the instrument holds, `attenuation.auto` included, and is carried by the analyzer mode only.
- **Detector and trace mode.** None of the four trace modes changes the detector (M8: from `NEG` and from `RMS`). `DET?` answers `APE`, `POS`, `NEG`, `SAMP`, `RMS` as written (M9).
- **Level offset.** `DISP:TRAC:Y:RLEV?` includes the offset: reference level −30 dBm with offset 3 dB reads −27 dBm.
- **Coupling.** With VBW auto on, VBW is 10 × RBW (1 MHz at RBW 100 kHz, 300 kHz at 30 kHz); the sweep time follows RBW and span (RBW 3 kHz at 2 MHz span: 0.223 s).
- **No battery on mains.** `SYST:POW:STAT?` answers `99.1e+36` with `SYST:POW:SOUR?` `ADAP`. Above 9.9e37 is `std::monostate`;
  another number outside 0–100 is `Error{Code::device_error}`.
- **Level unit.** The FSH converts the reference level when the unit changes and keeps the number in the new unit (bench 2026-12-11:
  −30 dBm reads back 76.99 dBµV, 7.071e-3 V, 1e-6 W and back to −30 dBm); the display range stays dB. The field units `DUVM`, `DUAM`,
  `V_M`, `W_M2` of the manual's list are refused with `-221,"Settings conflict;Unit not supported for current..."` while no transducer
  makes them available (bench 2026-12-11); the schema's choices are the five the instrument accepts in its current state.
- **Transducer catalog.** The FSH holds the transducer factors as files in `\Public\Transducers` (`MMEM:CDIR?` answers
  `"\Public"` on the bench); `MMEM:CAT?` there answers the two disk numbers first, then 9 fields per file — name, extension, size, modification date
  (year, month, day) and time (hour, minute, second) — on one line, the fields separated by `,` (bench 2026-12-11: the 92-file catalog arrived as
  one `,`-separated reply line; `Scpi::query` reads it). The bench catalog (2026-12-11) holds 92 files: 83 `pritrd` (primary factors),
  4 `sectrd` (secondary: `FSH-Z38`, `PreAmp`, `RAM`, `TSEMFZ2 example`) and 5 `isotrd` (isotropic factors: `RFEX_Dummy`, `TS-EMF_Example`,
  `TSEMF-B1_typical`, `TSEMF-B2_typical`, `TSEMF-B3_typical`); names hold spaces (`HA-Z350 700-4000`, `HL300 450-8000`). The plugin lists the
  `pritrd` files as the choices of `correction.transducer[1].select` and the `sectrd` files as those of `[2]` (id `<name>.<ext>`, label `<name>`),
  and sends neither the `isotrd` files nor a name the catalog does not hold: `SELect` creates a new factor for a name that does not exist (K40).
- **Transducer state table** (bench FSH20 V3.50, 2026-12-11; the same for `CORR:TRAN1` and `CORR:TRAN2`):

  | State | `SEL?` | `STAT?` (and `CORR:TRAN<c>?`) | `UNIT?` |
  | --- | --- | --- | --- |
  | no factor selected | `""` | no reply: the instrument logs `-200,"Execution error"` and the connection stays stuck — later queries time out — until it is reopened; a `SYST:ERR?` on the new connection may read `-410,"Query interrupted"` | no reply (the same) |
  | selected, off | the factor's label, quoted: `"HE200A-500-3000"`, `"CBL6111 "`, `"R&S HFH2-Z2 "` | `0` | the factor's unit: `DBVM`, `DBAM` |
  | selected, on | the label | `1` | the unit |

  The plugin never sends `STAT?` or `UNIT?` while `SEL?` answers `""` (§2b, §2c); the two `SEL?` queries go one per round trip, because a label may hold
  the `;` that separates replies. A combined state line separates its queries with `;:` as the settings query does: the FSH drops a query that follows a
  bare `;` (bench 2026-12-11: `CORR:TRAN1:STAT?;:CORR:TRAN1:UNIT?;CORR:TRAN2:STAT?;:CORR:TRAN2:UNIT?` answered three values, the second state query
  gone; with `;:` throughout, four). `SEL?` answers the factor's label, which need not be the file name (`HFH2-Z2.pritrd` holds the label `R&S HFH2-Z2 `):
  the plugin trims the reply's quotes and whitespace and matches it against the catalog names exactly; a label that matches none is reported as the
  selection's value as it stands, and the web UI shows a choice value outside its choices as an empty select, the value staying in the Details pane
  ([webui.md](../webui.md)). The file name a write selects is the plugin's copy and its read-back (§2c). The error queue belongs to the instrument, not
  to the connection: entries a stuck query left survive reopening (bench 2026-12-11), so a probe's next `SYST:ERR?` may read a stale `-410`; the plugin
  leaves no entries behind, for it never sends a query that hangs, and the open's `*CLS` clears the queue (§2).
- **Unit interplay with a transducer** (bench 2026-12-11; K40op §3.4.1). A `DBVM` (dBµV/m) primary switched on puts the axis in `DUVM` and shifts the
  reference level by the factor's maximum value (−30 dBm reads 107.5 dBµV/m with `HE200A-500-3000`); the instrument then accepts `UNIT:POW DUVM`,
  `V_M` and `W_M2` and refuses the other six with `-221,"Settings conflict;Unit not supported for current..."`. Switching it off restores the axis
  (`DBM`) and the reference level (−30). A `DBAM` (dBµA/m) primary fixes the axis in `DUAM` (−30 dBm reads 45.89 dBµA/m with `HFH2-Z2`) and accepts
  `UNIT:POW DUAM` only. A `DB` secondary (`FSH-Z38`) leaves the axis untouched and the five units selectable, but shifts the reference level by the
  factor's value like any transducer (−30 dBm reads −22.44 dBm with `FSH-Z38`, bench 2026-12-11); the field units stay refused. Without a
  transducer the five units are the ones the instrument accepts (M10). The schema's `unit.power` choices follow the axis unit the settings query and the
  status poll read (§4): `DUVM`, `V_M` or `W_M2` → those three; `DUAM` → `DUAM`; otherwise the five. K40op §3.4.1 deactivates V and W with a `dB`
  transducer; the bench FSH V3.50 accepts them with a `dB` secondary — the schema offers the five, and an instrument that refuses one answers `-221`
  (the entry `rejected` with the queue message). No `DB` or `W_M2` primary exists in the bench catalog; a `W_M2` axis is offered the `DUVM` family.
- **The transducer selection persists between sessions** like every other setting (§2b): open reads it and leaves it. There is no documented deselect,
  so a factor stays selected once chosen; the plugin and the hardware tests leave a selected factor switched off (§5).
- **GPS queries answer in every probed receiver state** (bench FSH20 V3.50, 2026-12-13, raw-SCPI probe; M15). The
  receiver switch changes no RF state, and the probe wrote it and put it back:

  | Receiver | `GPS?` | `CONN?` | `VAL?` | `LAT?` / `LONG?` | `ALT?` | `SAT?` | `QUAL?` | `CORR:FREQ?` |
  | --- | --- | --- | --- | --- | --- | --- | --- | --- |
  | off | `0` | `0` | `0` | `0,0,0.000` | `0.0` | `0` | `INS` | `1` |
  | on, no GPS receiver connected | `1` | `0` | `0` | `0,0,0.000` | `0.0` | `0` | `INS` | `1` |

  The on-and-connected row is not probeable on the bench: no GPS receiver is attached, so `CONN?` stays `0`; K40
  documents its `1` and the position line's answers, and the unit tests script them.
  The error queue stayed empty in both states. Two answers differ from K40: `CORR:FREQ?` answers `1` with the
  receiver inactive although the manual says `0`, and `QUAL?` answers the short form `INS` although the manual lists
  `INSufficient`. The plugin matches the quality reply against the manual's names: the reply is a case-insensitive
  prefix of at least three letters of one of the five names (`INS` and `INSufficient` are prefixes of
  `INSufficient`, `LOW` and `MED` of `LOW` and `MEDium`, and a reply longer than the name, or shorter than three
  letters, matches none), so both spellings land, and a word that matches none is `Error{Code::device_error}`. The fix is valid when
  `VAL?` answers `1` whatever the quality names it; the quality's id is the fix's choice then. The plugin's copy
  follows the reads: when the state line reads the receiver off or the connection lost (`GPS?` `0` or `CONN?` `0`), or
  a position line reads `VAL?` `0`, the copy of the
  five `position.*` values resets — `position.fix` `none`, the rest `std::monostate` — and the frames' provenance
  carries the reset copy. The zeros of `VAL?`,
  `LAT?`, `LONG?`, `ALT?` and `SAT?` while no fix is valid are placeholders, not a position: the plugin carries no
  coordinate and no satellite count while no fix is valid, and `position.fix` the state `none` (device model §5
  Position). The probe cannot reach the on-and-connected state: it keeps every individual GPS query safe, but not a
  connected receiver's own replies, which the unit tests script. The three-value state line and the status poll
  rest on the FSH's `;:` behaviour (§3, the transducer bullet) and are recorded by the hardware tests; the six-value
  position line is never sent on the bench (no GPS receiver is attached, so `CONN?` stays `0`), rests on the same
  `;:` behaviour alone and is scripted in the unit tests.
- **Trigger sources and the wait for a trigger** (bench FSH20 V3.50, 2026-12-13, raw-SCPI probes; M16). The bench accepts
  `TRIG:SOUR IMM`, `EXT` and `INT` in the frequency domain and `VID` in zero span; `TRIG:SOUR VID` outside zero span answers
  `-221,"Settings conflict;TraceVideo not allowed in norm..."` and leaves the source as it was. `TRIG:SLOP POS`/`NEG` are
  accepted and read back as written. While the FSH waits for an external trigger that never comes (nothing on the trigger
  input), `*ESR?` answers about every 150 ms with bit 0 clear, and the settings query, `INST?`, `STAT:QUES?`,
  `SYST:POW:SOUR?`, `SYST:POW:STAT?`, the GPS state line and the twelve-value status poll answer as well — the position
  line is not probed in the wait state (the bench cannot reach the on-and-connected state; the unit tests script the poll's
  position line) — while `TRAC:DATA? TRACE1` never returns a valid trace: the empty block `#10` in `FORM REAL,32`, an empty
  line or nothing in `FORM ASC` (both seen). `ABOR` ends the wait. A single measurement with the `INT` source ends on its own (1.06 s at the
  bench's window). The video trigger level exists — `TRIG:LEV:VID?` answers `50.000000`, the write is accepted (K40op
  §3.2.4.3: a percentage of the reference level; K40: 0–100 %, span = 0 only) — and the plugin offers it as `trigger.level`,
  field 26 of the settings query (M19, §4).
- **Input impedance** (bench 2026-12-13; K40 `INPut:IMPedance`, K40op §3.2.2.7; M17). `INP:IMP 75` assumes the R&S RAZ
  matching pad (25 Ω in series to the input) and corrects the levels; the manual's correction value is 1.76 dB =
  10 log(75/50). On the bench with its direct 50 Ω cable the whole trace rises: the median −94.5 dBm at 50 Ω reads −88.5 to
  −88.9 dBm at 75 Ω, a shift of 5.2–6.2 dB that varies ±0.5 dB between measurements (p10 and p90 shift alike), while the
  reference level number stays (−30 reads back −30) and field 19 reads `75.000000`. The two numbers describe different
  setups: the manual's 1.76 dB is the correction for the RAZ pad the 75 Ω setting assumes, the bench's shift is what the FSH
  applies with its direct cable; the plugin corrects nothing — the trace and the reference level are the instrument's. The
  level axis changes with it, so `input_impedance` is `shapes_data` and travels in the provenance of every frame (device
  model §6.2); `50` reads back as written.
- **Reference source** (bench 2026-12-13; K40 `[SENSe:]ROSCilator:SOURce`; M18). `ROSC:SOUR EXT` with nothing on the Ext
  Ref input is accepted and reads back `EXT`; the instrument reports no lock state anywhere — no error-queue entry,
  `STAT:QUES?` and `STAT:QUES:POW?` and `*ESR?` and `*STB?` stay `0`, `SYST:ACC?` answers `NONE`, the status poll unchanged
  — and it keeps measuring (the trace median as at `INT`). K40 documents no reference-status query, so the plugin reports
  the selection (`clock.source`) and no lock value. The selection is `shapes_data`: it picks the instrument's frequency
  reference, so a connected external reference moves the measured frequencies the frames carry; with nothing on the input
  the bench shows no data change and the plugin corrects nothing.
- **Video trigger level** (bench FSH20 V3.50, 2026-12-14, raw-SCPI probe; M19). `TRIG:LEV:VID?` answers `50.000000`
  in the frequency domain (span 2 MHz) and in zero span, and the settings query carries it as field 26. The write is accepted in **every span** — not only zero span, unlike `TRIG:SOUR VID`, which the instrument
  refuses elsewhere (the trigger bullet above) — and the value is kept; outside 0–100 it is refused with
  `-222,"Data out of range;TriggerLevelPercent[0] out of ..."` and keeps the value it had (150 and −10 probed).
  K40op §3.2.4.3: the level is a percentage of the reference level; K40: 0–100 % and the video trigger is "available for
  time domain measurements (span = 0)" — the level acts when the `video` source runs in zero span. The schema's unit is `%`
  (device model §5 Trigger).
- **Frequency offset** (bench 2026-12-14; K40 `[SENSe:]FREQuency:OFFSet`; M20). `FREQ:OFFS?` answers `0.000000`
  (*RST 0). A write of `FREQ:OFFS 1000` shifts the measurement window: `FREQ:STAR?`, `FREQ:STOP?` and `FREQ:CENT?`
  answer +1000 over the stored center (STAR 432921000, CENT 433921000 at center 433.92 MHz, span 2 MHz), and a write
  of `FREQ:CENT X` with the offset set lands the measurement center at X (with the offset back at 0 the center reads
  `X − 1000`). ±200 GHz, outside the manual's −100 to 100 GHz, is refused with `-222,"Data out of range;FreqOffset out
  of range."` and keeps the value it had. The offset moves the measured frequencies over the input (an external
  converter), so `freq.offset` is `shapes_data`: the frames' provenance carries it and its change raises the sequence.
- **Reference position** (bench 2026-12-14; K40 `DISPlay[:WINDow]:TRACe:Y[:SCALe]:RPOSition`; M21).
  `DISP:TRAC:Y:RPOS?` answers `10.000000` (*RST 10). The device takes `0` although the manual says 1–10, and rounds
  to whole numbers: 2.5 reads back 3, 0.6 reads back 1; `11` is refused with `-222,"Data out of
  range;FsmReferencePosition[0] out of..."`. K40 says the reference position cannot be modified on a linear scale —
  the bench accepts the write under `LIN` and keeps it. Display only: `TRAC:DATA?` does not change with it and the
  plot's level axis does not read it.
- **Y scale** (bench 2026-12-14; K40 `DISPlay[:WINDow]:TRACe<t>:Y:SPACing`; M22). `DISP:TRAC:Y:SPAC?` answers `LOG`
  (*RST logarithmic). `LIN` is accepted and reads back `LIN`; `XYZ` is refused with
  `-141,"Invalid character data;DISP:TRAC:Y:SPAC XYZ"`. Under `LIN`, `TRAC:DATA? TRACE1` still answers the levels in
  the selected level unit (the noise floor's median −94.5 under `LIN` and −94.8 under `LOG` at the same settings —
  the floor's spread between sweeps), so the scale is display only and `display.scale` is no `shapes_data`. K40 says
  the display range is fixed on a linear scale — the bench accepts `DISP:TRAC:Y 80` under `LIN` and reads it back.
- **Center step** (bench 2026-12-14; K40 `[SENSe:]FREQuency:CENTer:STEP`; M23). `FREQ:CENT:STEP?` answers the step in
  Hz (`1000000.000000`) and `FREQ:CENT:STEP:LINK?` answers `DIVTen` or `OFF`. The step is writable and keeps what is
  written under `LINK DIVTen`; fractions of a Hz keep (`1000.5` reads back `1000.500000`); `0` and `0.5` are refused
  with `-222,"Data out of range;CenterFreqStepSizeManual out of..."` (the manual: 1 Hz to fmax). `FREQ:SPAN:FULL` is
  an event — `FREQ:SPAN:FULL?` answers `-113,"Undefined header"` (K40: no query) — the device keeps no full-span
  state, so span full and the span auto/previous helpers are not offered; the `LINK` coupling is
  a front-panel helper and is not offered either.
- **Marker states and functions** (bench 2026-12-14, raw-SCPI probes; M24–M27). Under zero span `CALC:MARK1:X` takes
  seconds, not Hz (K40) — §2c refuses the marker actions there. The state queries answer in every
  state: `CALC:MARK1:STAT?` is `0`/`1` while the marker is off, `CALC:MARK1:X?` answers the kept position (`433.92e+6`,
  exponential notation) while the marker is off, `CALC:MARK1:COUN:STAT?`, `CALC:MARK1:FUNC:NOIS:STAT?` and
  `CALC:MARK1:FUNC:NDBD:STAT?` are `0`/`1` and `CALC:MARK1:FUNC:NDBD?` answers the distance (`3.000000`, *RST 3);
  the five form the save line of §2, one round trip. `CALC:MARK:AOFF` turns the markers off but — bench firmware —
  leaves the counter and the noise-marker state at `1`: a cleanup that switches a function off writes the explicit
  `OFF`, not only `AOFF`. **Counter.** `CALC:MARK1:COUN ON` is accepted in the continuous mode too; while the counter
  is off, `CALC:MARK1:COUN:FREQ?` gets **no reply** (the instrument logs `-221,"Settings conflict"` and the connection
  stays usable — later queries answer), and the plugin never sends it in that state. While it is on, the query answers
  the no-value sentinel `99.1e+36` (as `SYST:POW:STAT?` does without a battery) right after a synchronised single
  sweep and a frequency about 0.5 s later (`433920509.711669` with the marker at 433.92 MHz over the noise floor);
  the count updates per sweep and stays on re-queries without one. The Operating Manual: the counter stops the
  measurement at the marker position, a 0.1 Hz resolution, completely accurate readings only for a sine at least 20 dB
  above the floor — over the floor it answers a count that is no meaningful frequency, and K40 asks for single sweep
  mode for a valid result, which the actions run. **Noise marker.** `CALC:MARK1:FUNC:NOIS:RES?` while the noise marker
  is off answers the sentinel `99.1e+36` (no hang), and right after a synchronised sweep it answers the density in the
  selected level unit per Hz (Operating Manual: dBm/Hz, the marker pixel and four each side); probe values over the
  floor at 10 kHz RBW: −133.2 with the sample detector and −136.16 with the RMS — one reading of each pass, and the
  passes drift (the single-reading spreads below), so the 2.96 dB between them says nothing about the detectors; the
  means of the 16 same-sweep pairs agree within 0.05 dB ([measurement.md](../measurement.md), Noise marker): the device
  corrects both detectors to the same density, which the advanced-tier test checks. **N dB down.** Writing `CALC:MARK1:FUNC:NDBD <db>` sets the distance and leaves
  `STAT?` at `0` — `CALC:MARK1:FUNC:NDBD:STAT ON` switches the function on and places the two temporary markers; over
  the noise floor `FREQ?` and `RES?` answer the sentinel `99.1e+36` (Operating Manual: dashes when the spacing cannot
  be computed), and K40's example answers the two crossings as `f1,f2` in Hz and the bandwidth in Hz.
- **Tracking generator in the analyzer mode** (bench 2026-12-14, raw-SCPI probe; M28). The `SOUR:TG:*` commands are
  undefined in `SAN`: `SOUR:TG:POW -20`, `SOUR:TG ON` and `SOUR:TG OFF` each answer `-113,"Undefined header"` and
  `SOUR:TG:POW?` / `SOUR:TG:STAT?` get no reply — K40 lists the tracking generator among the network analyzer mode's
  commands (the network analyzer mode's rows of §4). The bench setup `fsh_input_10db` (port 2 → 10 dB attenuator → port 1) therefore
  carries no generator the spectrum-mode tests could switch on, and the advanced-tier comparison of the device counter
  against a signal is not runnable on this bench (measurement.md, Frequency counter). Re-measured on the
  2026-12-15 bench and extended (M30): all six `SOUR:TG` queries get no reply, the probe read a single `-113` entry
  back after a batch of five writes (M28 verified the per-write pattern), and `CAL:MODE?` / `CAL:STAT?` do the same in
  `SAN`.
- **The tracking generator in the network analyzer mode** (bench FSH20 V3.50, 2026-12-15, raw-SCPI probes; M33).
  `SOUR:TG:AUTO` keys it: with `AUTO ON` — the state the instrument holds and the plugin keeps — the generator is on
  and tracks the sweep, `SOUR:TG:STAT` writes are refused (`-221,"Settings conflict"`; the `-200` a probe read beside
  it was the stale entry of the unanswered `STAT?` query before it, M32) and `SOUR:TG:STAT?` gets no reply; with `AUTO OFF`, `STAT?` answers `0`/`1` and the writes
  are accepted, but the swept `TRAC:DATA? TRACE1` answers the no-value sentinel `-3.402823466e+038` at every point.
  Entering `NAN` does not switch the generator off (Operating Manual: the mode turns it on); it runs at the kept level
  while a sweep runs, so the bench rules keep it at or below −20 dBm in tests. `SOUR:TG:POW` rounds to whole dB
  (−23.5 reads back −24); `SOUR:TG:ATT?` mirrors it (`ATT` = −`POW`); `SOUR:TG:OFFS?` answers `0`; `SOUR:TG:FREQ?`
  gets no reply with `AUTO` on (the `AUTO` off state was not probed for it). The bench unit holds K42, the vector
  reflection and transmission measurements, and not K45, the vector voltmeter (M29).
- **The network analyzer's queries and settings** (bench FSH20 V3.50, 2026-12-15, raw-SCPI probes; M32, M34, M35,
  M36, M39, M40). In `NAN` these answer: `FREQ:CENT/SPAN/STAR/STOP?`, `BAND?`, `BAND:AUTO?`, `SWE:TIME?`,
  `SWE:TIME:AUTO?`, `SWE:COUN?`, `SWE:POIN?` (631, query only), `DISP:TRAC:MODE?`, `INP:ATT?`, `TRIG:SOUR?`,
  `TRIG:SLOP?`, `INIT:CONT?`, `MEAS:PORT?`, `MEAS:MODE?`, `MEAS:FORM?`, `MEAS:FUNC:SEL?`, `SOUR:TG:POW/ATT/OFFS/AUTO?`,
  `CAL:MODE?`, `UNIT:POW?`, `DISP:MAGN:REF?`, `DISP:MAGN:Y:SCAL?`, `DISP:MAGN:Y:SPAC?` and `DISP:REFL:UNIT?`, the two `STAT:QUES` flags,
  `SYST:POW:SOUR?`/`STAT?`, `MMEM:CDIR?`, the GPS state line, `DET?` and `FREQ:OFFS?`. These get no reply: `BAND:VID?`,
  `BAND:VID:AUTO?`, `INP:ATT:AUTO?`, `DISP:TRAC:Y:RLEV?`, `DISP:TRAC:Y?`, `INP:GAIN:STAT?`, `TRIG:LEV:VID?`,
  `CORR:TRAN<c>:SEL?`, `SOUR:TG:STAT?` and `SOUR:TG:FREQ?` with `AUTO` on, and `CAL:STAT?` before a sweep in the current
  settings (M38). The 27-field spectrum settings query holds queries that get no reply, so the plugin does not send it
  there — an inference from the shift rule; no probe sent it as a whole in `NAN`. The plugin's
  `NAN` lines hold only the always-answering queries: an unanswered query in a combined line drops its field and shifts
  the ones after it (M32), and every unanswered query leaves an entry in the error queue that poisons the checks of the
  commands after — `-113,"Undefined header"` for the queries undefined there, enough of them to overflow it
  (`-350,"Queue overflow"`, probe 7), and `-200,"Execution error"` for the state-dependent ones: probe 5's two lines
  with an unanswered `CAL:STAT?` returned exactly two `-200` reads after a `MEAS:FUNC:SEL` write whose read-back showed
  it applied, and probe 4's unanswered `SOUR:TG:STAT?` left a `-200` the write's own `-221` followed. A drain that reads
  such an entry after the next write misattributes it to that write. `UNIT:POW?` answers `MRHO` in `NAN`, the
  reflection unit, not the spectrum mode's level unit. The trace transfer (M34): with `MEAS:FORM MPH`, `TRACE1` answers
  631 magnitudes in dB — the corrected ratio, not a level — and `TRACE2` the 631 phases in degrees; with
  `MEAS:FORM MAGN`, `TRACE2` gets no reply; `FORM REAL,32` answers in `NAN` too; a single sweep took 1.0–2.3 s at
  IFBW 10 kHz. `MEAS:MODE` stays `VECT`: `SCAL` is refused (`-221`) in every order the probes tried from a fresh `NAN`
  entry — the held state, the `MEAS1:`/`MEAS2:` suffixes, the full word, the generator auto off, the `S22` selection,
  the refused `S11`/`S21` selections, a magnitude form first, the sweep running, after a single measurement (M34, M47) —
  and `VVMeter` needs the K45 that is not installed.
  The S-parameter selection couples the port (M35): `MEAS:FUNC:SEL S12|S22` are accepted in the port-2 direction,
  `S11`/`S21` are refused (`-221`), and the selection sets `MEAS:PORT?` (`S12` → 1, `S22` → 2) — a `MEAS:PORT` write
  against the current selection is refused, so the plugin never sends one. The window writes (M36): `FREQ:STAR 50000`
  is refused (`-222,"Data out of range;StartFreq[0] out of range."` — the 100 kHz floor), a 10 Hz span is accepted, and a
  `FREQ:STOP` write moves the other edge and the center with it (probe 6: the 10 Hz span stayed in one case and was
  re-derived to 2 GHz in the other). `BAND`,
  `SWE:COUN` and `DISP:TRAC:MODE` are writable and read back what is written, and an accepted `BAND` write outside the
  manual's range can move the window: `BAND 0.5` shrank the span from 2 GHz to 20 kHz with the center unchanged and the
  sweep time at 37.5 s (probe6, 2026-12-15). `TRIG:SOUR?` answers `IMM` on the bench in `NAN` (session, 2026-12-15).
  The continuous sweep runs in `NAN`:
  `INIT:CONT ON` and `TRAC:DATA?` answering the newest sweep, updated between reads; `INIT:CONT OFF` when it is already
  off is accepted and logs nothing — the `-200` reads that followed it in probes 4–5 were stale entries of the preceding
  combined lines (M32) — the plugin writes it unchecked.
- **The window after a single measurement** (bench FSH20 V3.50, 2026-12-15, hardware test recordings; M41, M42). After a completed single measurement under a
  `FREQ:STAR`/`FREQ:STOP` window in `NAN`, the next settings read-back showed a moved window: the frame test's two runs read back 100 kHz–2.05 GHz and
  449.95 MHz–1.55 GHz after their `MEAS:FUNC:SEL S22` write — neither the written window nor each other — while the settings test's S22 write with no
  measurement in between and probe 5's continuous-state write left the window; whether the measurement or the selection re-derives it was not isolated. The
  plugin reads the settings back after every write, so its copy, the schema and the frames follow the device. At the moved window the watch's first
  `TRAC:DATA? TRACE1` answered empty lines for about 1.1 s — five empty replies over six queries, within the 5 s limit's re-ask, as the spectrum watch's step 4 does — before the data
  arrived (M42). The trigger was isolated on 2026-12-18 (M44): the window re-derives on every `SOUR:TG:AUTO ON` write, while bare `*CLS;:INIT;*OPC` cycles and the
  other measurement-start writes leave it; the plugin queries `SOUR:TG:AUTO?` and writes it only when the generator does not track, and the window goes back after
  such a write (§2d, M46).
- **The first sweep fills the trace register** (bench FSH20 V3.50, 2026-12-18, raw-SCPI probes; M43). After `INIT:CONT ON` in `NAN` the register answers empty
  for about 0.6 s and then short non-empty replies whose count follows the fill, and the fill runs over about 2 s whatever the reported `SWE:TIME`: at the
  span 3.22 GHz window with 0.403 s reported, 0 values at t=0 and 0.55 s, 422 at 0.87 s and 631 at 2.17 s; the frame test's watch queried at T + 0.1 s
  and got 212 values (211 in the second run of the same day). Each short reply is a single `\n`-terminated line holding exactly the filled values — a
  raw capture read 5461 bytes with its one newline at the last byte, holding the 422 filled values — so the device answers the partial trace and no read cuts
  it. After the first fill the register stays at 631 and updates in place — no further short reply in 80 s of queries — and a short reply therefore only ever
  means the register is filling.
- **The thru's depression at 1562.1–1563.8 MHz** (bench FSH20 V3.50, 2026-12-18, raw-SCPI and plugin probes; M45). The `fsh_input_10db` thru carries a
  smooth depression whose absolute minimum is −15.78 dB at 1562.1–1563.8 MHz — fixed in absolute frequency over the 1500–1630, 1400–1700 and 1530–1600 MHz
  windows and unchanged between the 10 kHz and 100 kHz RBW; the original study's 48 single measurements over four windows and both paths found the same
  fixed depression (minimum ≈−15.7 dB), the phase passing smoothly through it. The depth is the window's own: 1.85 dB below the 1500–1630 window's median
  (−13.94 dB), the depression 39 MHz wide below it (1543.5–1582.3 MHz); against the original study's wider windows' medians (−9.5 to −9.9 dB) it reads
  5.8–6.2 dB, the extent below 1 dB of the run's median 260–490 MHz as the window gives. A measurement shows the depression only when its window contains
  the frequency: the plugin's flow holds the window (it queries `SOUR:TG:AUTO?` before any write, M46), so the thru test runs under the window it wrote —
  950 MHz–1.05 GHz, no depression — and its spread reads 0.265–0.277 dB over ten consecutive runs; M37's 0.27 dB spread of 2026-12-15 shows no depression,
  its window not recorded. In `SAN` over 1500–1630 MHz no tracking-generator signal reached port 1 — the trace is the noise floor (median −97.4 dBm,
  minimum −109.2 dBm) — and the `SOUR:TG` commands are refused there (M28, M30), so the dip is not measurable in `SAN`; the Operating Manual has the
  tracking generator in DTF too. Whether the depression is the cabling, the instrument or a signal from outside is not determined.
- **The calibration state** (bench FSH20 V3.50, 2026-12-15, raw-SCPI probes; M37, M38). The bench unit runs its
  factory calibration: `CAL:MODE?` answers `0` (no user calibration) in every state; `CAL:STAT?` answers `NORM` after a
  sweep in the current settings, the session log has it answer ~10 s after a mode switch without one, and probe 5's
  lines before a sweep got no reply — the plugin reads it after a measurement, the state in which it answers. The
  standing bench rule keeps the FSH's calibration never run or
  written; the plugin sends only these two queries. The correction is real and visible: the `fsh_input_10db` thru's
  S12 reads a median −9.92 dB over 100 MHz at 1 GHz, spread 0.27 dB (min −10.06, max −9.79), and it does not follow
  the tracking generator's level (−9.93, −9.94 and −9.94 dB at −20, −30 and −40 dBm) — the instrument reports the
  corrected ratio, its phase varying over the span (−88 to +16°); the data is usable without a server-side error
  correction. `calibration.active` reports the state (§4).

## 4. Schema

Commands are as sent (§2); "field n" is a field of the settings query. Ranges are for display; the plugin enforces none. The schema
follows the mode: a mode change, also from the front panel, is a `changed` value of `mode` and a schema change with it (device model §5 `device.mode`).
The spectrum analyzer's schema declares the groups `frequency`, `amplitude`, `setup`, `position` and `markers` (the network analyzer's: `setup`) — group ids in the
web UI's chip vocabulary (doc/webui.md#screens) — and lists its parameters in the front panel's menu order: `mode`
first, then Frequency, Bandwidth, the detector and trace rows, Amplitude, Sweep, Trigger, Setup and Position; the
ungrouped parameters keep their place through their tags, and the three marker result actions sit in `markers`. The
order is display only: the reads are the fixed SCPI strings of §2c whatever the schema order is. `trigger.source` and
`trigger.slope` carry the tag `spectrum.trigger` (the tinySA and the RSA carry the same tag; device model §5 Trigger fixes the ids, labels and
`tag_value`s once, and the FSH's choices map onto the shared `tag_value`s, `internal` with `vendor:internal`);
`trigger.level` carries it — the FSH's video trigger level is a percentage of the reference level, and the
unit row of device model §5 Trigger says the unit follows the device's trigger. `input_impedance`, `clock.source`,
`freq.offset`, `sweep.center_step`, `display.scale` and `display.ref_position` carry no tag: no other plugin offers
them, so device model §5 defines nothing for them yet; a tag comes when two devices share the
function, and then device model §5 fixes the id, label and unit once. The rows split by
mode: the transducer, GPS, trigger and the three marker result actions are the spectrum analyzer's, and the network analyzer's schema carries none of them — a `run`
of a marker action there is rejected with §2c's message; `mode`, `options`, `power_source`, `battery_percent` and `continuous`/`single_sweep` are carried by both schemas. The mode's own rows are the block below (§2c, §2d).

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set |
| --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (`SAN`), `network_analyzer` (`NAN`), `other`; `analyzer` and `network_analyzer` writable, `other` rejected | rw | yes | `device.mode` | `INST?` / mode switch (§2b) |
| `sweep.start`, `sweep.stop` | real, Hz | 0 to the highest frequency (§2a) | rw | yes | `spectrum.start`, `spectrum.stop` | center ∓ span/2 / window rule (§2c) |
| `sweep.center`, `sweep.span` | real, Hz | center 9 kHz to the highest; span 0 or 10 Hz to the highest | rw | yes | `spectrum.center`, `spectrum.span` | fields 1, 2 / `FREQ:CENT`, `FREQ:SPAN` |
| `sweep.points` | integer | `allowed` 631 | rw | yes | `spectrum.points` | constant; another value is `coerced` to it |
| `freq.offset`, label Frequency offset | real, Hz | −100 GHz to 100 GHz (the manual; the bench refuses ±200 GHz with −222 and keeps the value, §3) | rw | yes | | field 23 / `FREQ:OFFS`; the offset shifts the measurement window — `sweep.start/stop/center` and the frames' x axis follow the read-back center (§2c, §3) |
| `sweep.center_step`, label Center step | real, Hz | 1 Hz to the highest frequency (§2a; the bench refuses 0 and 0.5 with −222 and keeps whole and fractional Hz, §3) | rw | no | | field 27 / `FREQ:CENT:STEP`; tuning state; the `FREQ:CENT:STEP:LINK` coupling is not offered (§3) |
| `rbw`, `rbw.auto` | real, Hz; boolean | `allowed` 1, 3, 10, 30, 100, 300, 1k, 3k, 10k, 30k, 100k, 200k, 300k, 1M, 3M, 5M | rw | yes | `spectrum.rbw` | fields 3, 4 / `BAND`, `BAND:AUTO` |
| `vbw`, `vbw.auto` | real, Hz; boolean | `allowed` 1, 3, 10, 30, 100, 300, 1k, 3k, 10k, 30k, 100k, 300k, 1M, 3M | rw | yes | `spectrum.vbw` | fields 5, 6 / `BAND:VID`, `BAND:VID:AUTO` |
| `detector` | choice | `auto_peak` (`APE`, tag_value `peak`: positive peaks only), `peak` (`POS`), `neg_peak` (`NEG`), `sample` (`SAMP`), `rms` (`RMS`) | rw | yes | `spectrum.detector` | field 7 / `DET` |
| `trace[1].mode` | choice | `clear_write` (`WRIT`), `max_hold` (`MAXH`), `min_hold` (`MINH`), `average` (`AVER`) | rw | yes | `spectrum.trace_mode` | field 8 / `DISP:TRAC:MODE` |
| `trace[1].average_count` | integer | 1–999 | rw | yes | `spectrum.average_count` | field 9 / `SWE:COUN`; `applies_when` `trace[1].mode` is `max_hold`, `min_hold` or `average` |
| `unit.power` | choice | the five `DBM`, `DBUV`, `DBMV`, `V`, `W` without a field-strength transducer on; `DUVM`, `V_M`, `W_M2` with a `DBVM` one on; `DUAM` with a `DBAM` one on (§3) — the id is the manual's spelling and what is sent; `label` and `tag_value` the symbol the instrument shows: dBm, dBµV, dBmV, V, W, dBµV/m, V/m, W/m², dBµA/m | rw | yes | `spectrum.level_unit` | field 22 / `UNIT:POW`; a write is a schema change (§2c); the choices follow the axis unit (§3) |
| `ref_level` | real, the level unit | −120 to 30 dBm, converted with the unit like the value (display only, not enforced; the field takes the converted number, §3); no range in the field units `DUVM`, `V_M`, `W_M2`, `DUAM`, whose conversion to dBm depends on the factor the device holds (§3) | rw | yes | `spectrum.ref_level` | field 10 / `DISP:TRAC:Y:RLEV`; the `unit` string and the range follow `unit.power` |
| `ref_level.offset` | real, dB | −200 to 200 | rw | yes | | field 11 / `DISP:TRAC:Y:RLEV:OFFS` |
| `display.range` | real, dB | 1 to 150 (measured 2026-12-11; the FSH rounds to whole dB) | rw | no | `spectrum.display_range` | field 21 / `DISP:TRAC:Y` |
| `display.scale`, label Y scale | choice | `log` (`LOG`), `linear` (`LIN`) — the labels Log, Linear; the bench keeps the display range and the reference position writable under `LIN` although the manual fixes them there (§3) | rw | no | | field 25 / `DISP:TRAC:Y:SPAC`; display only — `TRAC:DATA?` keeps the level unit under `LIN` (§3) |
| `display.ref_position`, label Reference position | real, % | 0 to 10 (the manual says 1–10; the bench takes 0 and rounds to whole numbers, refuses 11 with −222, §3) | rw | no | | field 24 / `DISP:TRAC:Y:RPOS`; display only (§3) |
| `attenuation`, `attenuation.auto` | real, dB; boolean | 0 to 40, step 5 (the same with the preamp, M2) | rw | yes | `spectrum.attenuation` | fields 12, 13 / `INP:ATT`, `INP:ATT:AUTO` |
| `max_input_level` | real, dBm | 30 or 20 by the rule of §3 (Maximum input level) | r | no | `device.max_input_level` | derived from field 12 of the settings query; the analyzer mode only |
| `preamp` | boolean | | rw | yes | `spectrum.preamp` | field 14 / `INP:GAIN:STAT` |
| `sweep_time`, `sweep_time.auto` | real, s; boolean | min 0.02 s in auto, manual below 0.02 s refused (M3), max 1000 | rw | yes | `spectrum.sweep_time` | fields 15, 16 / `SWE:TIME`, `SWE:TIME:AUTO` |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; false: `INIT:CONT OFF` while sweeping, measures only when armed; true: `acquire` reads the continuously running sweep (§2d) |
| `trigger.source`, label Trigger source | choice | `free_run` (`IMM`), `external` (`EXT`), `internal` (`INT`), `video` (`VID`) — the choice labels Free run, External, Internal, Video; the bench accepts the first three in the frequency domain and `VID` in zero span, elsewhere the instrument refuses `VID` with `-221` and the entry is rejected with that message (§3); the `tag_value`s are the shared ones of device model §5 Trigger — `free_run`, `external`, `video` — and `vendor:internal` for `INT` | rw | yes | `spectrum.trigger` | field 17 / `TRIG:SOUR`; the single measurement runs under it (§2d), the continuous watch waits for a signal trigger (§2d) |
| `trigger.level`, label Trigger level | real, % | 0 to 100 (the bench refuses 150 and −10 with −222 and keeps the value, §3) | rw | yes | `spectrum.trigger` | field 26 / `TRIG:LEV:VID`; the video trigger threshold as a percentage of the reference level; the write is accepted in every span and acts under the `video` source in zero span (§3); the id, label and unit are device model §5 Trigger's |
| `trigger.slope`, label Trigger slope | choice | `rising` (`POS`), `falling` (`NEG`) — the labels Rising, Falling; the `tag_value`s `rising`, `falling` (device model §5 Trigger) | rw | yes | `spectrum.trigger` | field 18 / `TRIG:SLOP` |
| `input_impedance`, label Impedance | real, Ω | `allowed` 50, 75 — the number the settings query answers and K40 takes (the survey's model column calls it a choice; the tag is empty either way) | rw | yes | | field 19 / `INP:IMP`; 75 Ω assumes the RAZ matching pad and corrects the levels (§3) |
| `clock.source` (the id of the RSA and the SDRs), label Clock source | choice | `internal` (`INT`), `external` (`EXT`) — the labels Internal, External | rw | yes | | field 20 / `ROSC:SOUR`; the FSH reports no lock state (§3) |
| `correction.transducer[1].state`, `correction.transducer[2].state` | boolean | false while no factor is selected | rw | yes | `correction.transducer` | `CORR:TRAN<c> ON/OFF`, `STAT?` read-back; a write while no factor is selected is rejected and sends nothing (§2c) |
| `correction.transducer[1].select`, `correction.transducer[2].select` | choice | the factor file names the catalog holds: `pritrd` for [1], `sectrd` for [2]; id `<name>.<ext>`, label `<name>`; no value while nothing is selected (§3) | rw | yes | `correction.transducer` | `CORR:TRAN<c>:SEL '<name>.<ext>'`; an id outside the list is rejected and sends nothing; the read-back is the plugin's copy (§2c) |
| `correction.transducer[1].unit`, `correction.transducer[2].unit` | text | the factor's unit by SCPI name: `DBVM`, `DBAM`, `DB` (§3) | r | yes | `correction.transducer` | `CORR:TRAN<c>:UNIT?`; nothing selected: no value |
| `gps.receiver` | boolean | | rw | no | | `SYST:POS:GPS?` / `SYST:POS:GPS ON\|OFF`; open reads the state, the poll and the reads track a front-panel change (§2b, §2c, §2d) |
| `position.latitude`, `position.longitude` | real, ° | −90 to 90, −180 to 180 | r | no | `device.position` | position line (§2b step 7): `<sign><degrees>,<minutes>,<seconds>` converted to decimal degrees; no value while no fix is valid |
| `position.altitude` | real, m | | r | no | `device.position` | position line: the altitude in m above sea level; no value while no fix is valid |
| `position.fix` | choice | `none`, `insufficient`, `low`, `medium`, `high`, `excellent` — the choice id the lowercased quality name, the labels `No fix`, `Insufficient`, `Low`, `Medium`, `High`, `Excellent`; `tag_value` `none` and `vendor:<id>` of the id (`vendor:insufficient`, …) (§3) | r | no | `device.position` | `VAL?` and `GPS:QUAL?` of the position line: `none` while `VAL?` is `0`, else the quality's id |
| `position.satellites` | integer | | r | no | `device.position` | position line: the satellites the receiver tracks; no value while no fix is valid |
| `gps.correction` | real | | r | no | | state line: the frequency correction factor; `1` while the receiver is inactive (§3) |
| `options`; `power_source` | text; choice | `mains` (`ADAP`), `battery` (`BATT`) | r | no | | `*OPT?` at open; `SYST:POW:SOUR?` — the queries answer in `NAN` too (M39) |
| `battery_percent` | real, % | 0–100; `std::monostate` when none | r | no | | `SYST:POW:STAT?` |
| stream `spectrum` | `trace[1]` in the level unit vs Hz (zero span: s) | | | | | continuous: `INIT:CONT ON`, `FORM REAL,32` (held across the frames), `TRAC:DATA? TRACE1`, `FORM ASC` + `INIT:CONT ON` at idle/close, no trace query while the source waits for a trigger (§2d); armed: `INIT:CONT OFF`, `TRIG:SOUR <the user's source>`, `*CLS;:INIT;*OPC`, `*ESR?`, `TRAC:DATA? TRACE1` |
| actions `frequency_counter`, `noise_marker`, `ndb_down` | long-running, cancellable; no tag (device model §5 Device marker results) | `frequency_counter`: argument `frequency` (real, Hz), result `frequency` (real, Hz); `noise_marker`: argument `frequency`, result `noise` (the level unit per Hz, unit `""`); `ndb_down`: arguments `frequency`, `db` (real, dB), results `left_frequency`, `right_frequency` (real, Hz), `bandwidth` (real, Hz) | run | — | | one sweep synchronised to its end under marker 1, the device back as found after it (§2c); the sentinel `99.1e+36` carries no value; a `frequency` argument under zero span answers `Error{Code::invalid_argument}` (§2c) |
| peak search and delta markers, channel power at the marker, native measurements, other modes, DTF, power meter | | the plugin offers none of them — the schema of either mode carries no parameter or action for any; the native measurements are not the plugin's, markers in `NAN` run through layer 2 | | | | |
| **network analyzer mode** — the schema of the mode: the shared rows above (`mode`, `options`, `power_source`, `battery_percent`) carry over, the spectrum analyzer's transducer, GPS, trigger and marker rows do not exist in it, and the mode's own rows are: | | | | | | |
| `sweep.start`, `sweep.stop` | real, Hz | 100 kHz to min(8 GHz, the highest frequency) (the bench refuses 50 kHz with −222, M36) | rw | yes | `spectrum.start`, `spectrum.stop` | derived from fields 1–2 of the network analyzer settings query (center ∓ span/2) / `FREQ:STAR`, `FREQ:STOP` in the order of §2c |
| `sweep.points` | integer | `allowed` 631 | rw | yes | `spectrum.points` | constant; another value is `coerced` to it (`SWE:POIN?` answers 631, query only) |
| `if_bandwidth`, label IF bandwidth | real, Hz, log scale | 1 Hz to 3 MHz (the manual's resolution-bandwidth range; the bench accepts 0.5 Hz — and shrinks the span to 20 kHz with it — and 7777 Hz, M39; the plugin enforces nothing) | rw | yes | `vna.if_bandwidth` | field 3 / `BAND` |
| `s_parameters.select` | choice | `transmission` (`S12`, tag_value `s12`), `reflection` (`S22`, tag_value `s22`) — the tracking generator's port 2 direction; `S11`/`S21` need the port the bench cannot select (M35) | rw | yes | `vna.parameters` | field 8 / `MEAS:FUNC:SEL`; a change is a schema change (the stream's channels) |
| `generator.level`, label Level | real, dBm | −40 to 0, step 1 (the manual; the bench rounds −23.5 to −24, M33) | rw | yes | `generator.level` | field 9 / `SOUR:TG:POW`; no `generator.output` in the network analyzer mode (device model §5: the stimulus is on while the sweep runs), and no `generator.frequency` either — the tracking generator has no frequency of its own, it tracks the sweep, and `SOUR:TG:FREQ?` gets no reply (M33) |
| `calibration.active`, label Calibration | text | `approximated` (`CAL:STAT?` `APPR`), else `user` (`CAL:MODE?` 1), else `factory` (`CAL:MODE?` 0, `CAL:STAT?` `NORM` — the bench's state, the factory calibration active by default, Operating Manual); `CAL:STAT?` reads only after a measurement (§2d), the state in which it answers; the value stands on `CAL:MODE?` before it | r | yes | `vna.calibration` | field 10 and `CAL:STAT?` after a measurement (§2d); the FSH's calibration is never run or written (standing bench rule) |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | field 11; as in `SAN` (§2d) |
| stream `s_parameters` | one channel, `s12` or `s22` per `s_parameters.select`: complex linear (magnitude and phase of `MEAS:FORM MPH` combined, §2d), unit `""`, vs Hz (zero span: s) | | | | | `TRAC:DATA? TRACE1`, `TRAC:DATA? TRACE2` |
| scalar measurement mode, the device's measurement formats | | the plugin offers none of them — the schema carries no parameter or action for any. `MEAS:MODE SCAL` is refused on the bench in every order tried (M47) and `MEAS:MODE` stays unwritten; `MEAS:FORM` stays the plugin's internal read format (`MPH`, §2d): every format the network analyzer offers is computed by layer 2 from the complex data (doc/measurement.md#vna-formats) — cable loss by its cable-loss measurement — and drawn by the web UI's views (doc/webui.md#vna-views) | | | | |
| the device's trace math (`CALC:MATH`, memory) | | not yet decided: the probe of whether `TRAC:DATA?` returns the math result was cut short when the FSH's port died (2026-12-18); the plugin sends no `CALC:MATH` command meanwhile. The manual names no query for the math result or the memory trace, and layer 2's memory math covers the same ground (doc/measurement.md#trace-math) | | | | |

## 5. Safety and tests

### Safety ([bench rules](../development/hardware_bench.md))

- In `SAN` the generator is off and the plugin sends no generator command there. In `NAN` the tracking generator runs at the level the instrument holds while a sweep runs (M33): the tests in `NAN` keep it at or below −20 dBm (bench rule 3), and the fixture's teardown reopens the device, whose open switches the instrument back to `SAN` where the generator is off (rule 4). The plugin's mode switch sends no generator command (§2b). Port 2 → 10 dB attenuator → port 1 stays cabled; the spectrum tests see the noise floor.
- The FSH's calibration is never run or written ([bench rules](../development/hardware_bench.md) rule 9): the plugin sends only the two queries `CAL:MODE?` and `CAL:STAT?` (§2).
- No query that gets no reply in `NAN` is sent there (M32, M39): one of them in a combined line drops its field and shifts the rest, and the unanswered queries fill the error queue (`-113`, and `-350` on overflow) that the plugin's checked commands read (M32).
- `AFshInNetworkModeOpensInTheNetworkAnalyzerMode` sends `INST NAN` and then `SOUR:TG:POW -40` on a raw `TcpSocket`. In between, for under a second, the generator runs
  at its kept level: at most 0 dBm, −10 dBm at port 1 (rule 1). In `SAN` the generator is off.
- Every fixture's teardown, also on failure, closes the device. It then opens with `open_fsh` once more, which changes nothing, and writes `mode` `analyzer`, so an instrument left in `NAN`
  ends in `SAN` with the generator off (rule 4).
- The transducer test selects and switches transducer factors on the bench FSH: `SEL` only with a file name from the catalog just read (a name the FSH does not hold would
  create a factor, K40), `MMEM:CDIR` only to `\Public\Transducers` and back (§2), and no `STAT?`/`UNIT?` query while no factor is selected (§3). The test
  restores the selection, the state and the level unit it found; there is no documented deselect, so a factor the test selected stays selected and switched
  off, and the test says so (bench rules).
- The GPS test switches the GPS receiver on the bench FSH: the switch changes no RF state, and `AFshSwitchesTheGpsReceiverAndReadsBackItsState` writes the state it
  found back in its body and names it in the fixture's `restore_lines`, so it goes back also when an assert fails (§5).
- `AFshWaitsForAnExternalTriggerAndIsCancelled` switches the trigger source to `external`: nothing transmits, the
  trigger input stays unconnected, and the test's last write (the found source back) drops the waiting measurement with its
  `ABOR`; the fixture's `restore_lines` hold the found source, slope, impedance and reference, also when an assert fails.
- `AFshReadsTheDeviceMarkerResults` switches marker 1 and its functions on the instrument and puts them back as the action found them, also when it is
  cancelled (§2c); the actions change no RF state and switch no output on, and the FSH has no output in `SAN` (M28).
  `AFshWritesAndReadsBackTheMinorSettings` writes the five minor settings and its `restore_lines` hold the found values,
  also when an assert fails; `AFshReadsTheDeviceMarkerResults` reads the settings as found and restores the span it
  zero-spanned in its body.

### Measurements recorded on the bench

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| M1 | `BAND:AUTO OFF`, `BAND:VID:AUTO OFF`, `INP:ATT:AUTO OFF`, `SWE:TIME:AUTO OFF` accepted; a lone value's effect on its auto switch | `AFshReadsBackEverySetting` | §2c (accepted; a lone value switches its auto off) |
| M2 | RBW 4 kHz, attenuation 7 dB: rounded, clamped or refused; attenuation range with the preamp on; span 30 GHz: refused (queue text) or clamped | same | §2c, §4, §5 (rounded: 3 kHz, 5 dB; 40 dB with preamp; 30 GHz refused) |
| M3 | Minimum sweep time (auto, manual); zero-span axis | same, `AFshSweepsInZeroSpanAndWithAnAverage` | §4, §2d (auto 0.02 s; axis 0 to the sweep time) |
| M4 | `*ESR?` latency during a 10 s sweep | `AFshSweepOfTenSecondsReportsProgress` | §2 (median 28 ms, maximum 815 ms) |
| M5 | A second TCP connection while one is open: accepted? effect on the first | `AFshIsDiscoveredAndIdentified` | §1 (accepted, harmless) |
| M6 | Durations at sweep time 0.02 s, 0.1 s, 10 s and count 4: the 0.3 s constant | the sweep tests (single measurement mode; the 0.02 s count-1 duration is a measurement no current test repeats) | §2d (1.24, 0.72, 10.75, 1.84 s) |
| M7 | A settings query during a sweep leaves it running | `AFshSweepOfTenSecondsReportsProgress` | §2c (it does) |
| M8, M9 | Which trace modes change the detector; `DET?` replies for `APE`, `NEG`, `SAMP` | `AFshReadsBackEverySetting` | §3 (none; the names as written) |
| M10 | Which units of the manual's list the bench FSH accepts in `SAN` without a transducer (the field units refused: a raw-SCPI probe, bench 2026-12-11) | `AFshWritesAndReadsBackTheLevelUnit` | §3 (five accepted, the field units refused), §4 (the choices) |
| M11 | The reference level the instrument converts to when the unit changes | same | §2c, §3 (−30 dBm reads back 76.99 dBµV, 7.071e-3 V, 1e-6 W) |
| M12 | The trace's numbers come in the selected unit: each unit's frame median follows the dBm median by that unit's conversion (§3) | same | §2d (Frame) |
| M13 | Which transducer queries answer in which state; the catalog format; `SEL?` answers the factor's label, not the file name (raw-SCPI probes, bench 2026-12-11) | `AFshSelectsAndSwitchesATransducerFactor` (its open and writes run the state table) | §3 (state table), §2b |
| M14 | Which units the instrument accepts with a `DBVM`, `DBAM` or `DB` transducer on; the axis and reference level a field-strength factor moves (raw-SCPI probes, bench 2026-12-11) | same (it confirms the `DBVM` path: axis `DUVM`, the three choices, the frame unit) | §3, §4 |
| M15 | Which GPS queries answer in which receiver state, and the bench's `QUAL?` and `CORR:FREQ?` answers (raw-SCPI probe, bench 2026-12-13) | `AFshSwitchesTheGpsReceiverAndReadsBackItsState` (its open and writes run the state table) | §3 (state table), §2b, §2d |
| M16 | Which trigger sources the bench accepts and which queries answer while the FSH waits for an external trigger that never comes (raw-SCPI probes, bench 2026-12-13) | `AFshWaitsForAnExternalTriggerAndIsCancelled` (its writes run the wait; the accepted-source table is the probe's) | §3 (the trigger bullet), §2d, §4 |
| M17 | The level shift 75 Ω makes on the bench's direct 50 Ω cable (raw-SCPI probe and the hardware test's frames, bench 2026-12-13) | `AFshWritesTheImpedanceAndTheLevelsFollow` | §3, §4 |
| M18 | What `ROSC:SOUR EXT` with nothing on the reference input reports: no error, no status bit, the measurement unaffected (raw-SCPI probe, bench 2026-12-13) | `AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference` (its reference write runs the state) | §3 |
| M19 | `TRIG:LEV:VID`: the write is accepted in every span, the level is a percentage 0–100, outside the range it is refused (−222) and keeps the value (raw-SCPI probe, bench 2026-12-14) | `AFshWritesAndReadsBackTheMinorSettings` | §2, §3, §4 |
| M20 | `FREQ:OFFS`: the offset shifts the window replies, `FREQ:CENT X` lands the measurement center at X, ±200 GHz is refused (−222) and keeps the value (raw-SCPI probe, bench 2026-12-14) | same | §2, §2c, §3, §4 |
| M21 | `DISP:TRAC:Y:RPOS`: the device takes 0 (the manual says 1–10), rounds to whole numbers, refuses 11 (−222), and takes the write under `LIN` although the manual fixes it there (raw-SCPI probe, bench 2026-12-14) | same | §2, §3, §4 |
| M22 | `DISP:TRAC:Y:SPAC`: `LOG`/`LIN` read back, `XYZ` refused (−141), `TRAC:DATA?` keeps the level unit under `LIN`, `DISP:TRAC:Y` is writable under `LIN` (raw-SCPI probe, bench 2026-12-14) | same | §2, §3, §4 |
| M23 | `FREQ:CENT:STEP`/`:LINK`: both answer, the step keeps whole and fractional Hz and is refused below 1 Hz (−222); `FREQ:SPAN:FULL?` answers −113 (an event, no state) (raw-SCPI probe, bench 2026-12-14) | same | §2, §3, §4 |
| M24 | The marker state queries answer in every state (`CALC:MARK1:STAT?`, `:X?`, `:COUN:STAT?`, `:FUNC:NOIS:STAT?`, `:FUNC:NDBD:STAT?`, `:FUNC:NDBD?`, one save line); `CALC:MARK:AOFF` leaves the counter and noise states as they are (raw-SCPI probe, bench 2026-12-14) | `AFshReadsTheDeviceMarkerResults` (its actions run the save and the restore) | §2, §3 |
| M25 | The counter: `COUN:FREQ?` while the counter is off gets no reply and logs −221; while it is on it answers the sentinel `99.1e+36` right after a synchronised sweep and the count about 0.5 s later, per sweep (raw-SCPI probe, bench 2026-12-14) | same | §2, §3 |
| M26 | The noise marker: `RES?` while off answers the sentinel (no hang), right after a synchronised sweep it answers the density; the 16-pair comparison against the layer-2 formula (measurement.md) (raw-SCPI probe, bench 2026-12-14) | `AFshReadsTheDeviceMarkerResults`, `AFshNoiseMarkerAgreesWithTheLayerTwoNoiseMarker` | §2, §3, measurement.md |
| M27 | N dB down: the distance write leaves `STAT?` at 0, `STAT ON` switches the function on; over the floor `FREQ?` and `RES?` answer the sentinel (raw-SCPI probe, bench 2026-12-14) | `AFshReadsTheDeviceMarkerResults` | §2, §3 |
| M28 | The tracking generator in `SAN`: `SOUR:TG:POW -20`, `SOUR:TG ON\|OFF` answer −113 and `SOUR:TG:POW?`/`STAT?` get no reply — a network-analyzer subsystem (raw-SCPI probe, bench 2026-12-14) | none (the probe only; re-measured and extended, M30) | §3, §5, measurement.md |
| M29 | The bench options: `*OPT?` `K40,K42,K43,K15,K16` — K42 the vector measurements, K45 the vector voltmeter absent (raw-SCPI probes, bench 2026-12-15) | the NAN tests (their open reads the options) | §1, §3 |
| M30 | The tracking generator in `SAN`: the six `SOUR:TG` queries get no reply; the probe read a single `-113` entry back after a batch of five writes (M28 verified the per-write pattern); `CAL:MODE?`/`CAL:STAT?` likewise (raw-SCPI probes, bench 2026-12-15) | none (the probe only; M28's extension) | §3 |
| M31 | The mode-switch durations: `SAN`→`NAN` 3.7–6.0 s, `NAN`→`SAN` 10.6–15.97 s (the 2026-12-18 probes read 15.72 and 15.97 s into `SAN`); the old mode answers for a short while and is then deaf — under 0.5 s in the recordings, up to about 1 s on the bench (probe 3, session; the hardware tests' switches read 5.4–5.5 s and 11.8–13.3 s, raw recordings) (raw-SCPI probes and hardware tests, bench 2026-12-15, 2026-12-18) | `AFshSwitchesToTheNetworkAnalyzerAndBack` | §2, §2b |
| M32 | Which queries answer in `NAN`; the combined line's field shift; the queue pollution of unanswered queries (raw-SCPI probes, bench 2026-12-15) | the NAN tests (their reads run the lines) | §2, §3 |
| M33 | The TG in `NAN`: `AUTO` on — on and tracking, `STAT` refused and unanswered; `AUTO` off — `STAT` answers, the swept trace is the sentinel; `POW` rounds to whole dB; `ATT` mirrors `POW` (raw-SCPI probes, bench 2026-12-15) | `AFshWritesAndReadsBackTheNetworkAnalyzerSettings`, `AFshDeliversANetworkAnalyzerFrame` | §2, §3, §4 |
| M34 | The NAN trace transfer: `MPH` `TRACE1` the magnitude in dB and `TRACE2` the phase in degrees; `MAGN` `TRACE2` no reply; `REAL,32` answers in `NAN` too; 631 points; a single sweep 1.0–2.3 s at IFBW 10 kHz; `MEAS:MODE` stays `VECT`: `SCAL` refused (−221), `VVMeter` needs the K45 that is not installed (raw-SCPI probes, bench 2026-12-15) | `AFshDeliversANetworkAnalyzerFrame` | §2, §3, §2d |
| M35 | The FUNC:SEL/port coupling: `S12`/`S22` accepted, `S11`/`S21` refused (−221); the selection sets `MEAS:PORT?`; a `MEAS:PORT` write is refused (raw-SCPI probes, bench 2026-12-15) | `AFshWritesAndReadsBackTheNetworkAnalyzerSettings` | §2, §3, §4 |
| M36 | The window writes: `FREQ:STAR 50000` refused (−222); a 10 Hz span accepted; a `FREQ:STOP` write moves the other edge and the center with it (the span stayed 10 Hz in one case, was re-derived in the other) (raw-SCPI probes, bench 2026-12-15) | `AFshWritesAndReadsBackTheNetworkAnalyzerSettings` | §2c, §3, §4 |
| M37 | The thru measurement: the S12 median −9.92 dB, spread 0.27 dB, independent of the TG level; the phase varies over the span; the hardware test's recording reads median −9.93 dB, spread 1.20 dB (min −10.71, max −9.51) (raw-SCPI probes and hardware test, bench 2026-12-15) | `AFshMeasuresTheThruOfTheTrackingGenerator` | §3, §5 |
| M38 | The calibration state: `CAL:MODE?` 0 in every state; `CAL:STAT?` `NORM` after a sweep in the current settings and ~10 s after a mode switch in the session log, no reply in probe 5's lines before a sweep — the factory calibration active; the data usable as a ratio (raw-SCPI probes, bench 2026-12-15) | `AFshDeliversANetworkAnalyzerFrame` (its measurement runs the read) | §3, §4 |
| M39 | The NAN system queries: `SYST:POW:*`, `MMEM:CDIR?`, the GPS state line and `DET?` answer; `CORR:TRAN*:SEL?`, `DISP:TRAC:Y*`, `INP:GAIN:STAT?` and `TRIG:LEV:VID?` do not; `BAND`, `SWE:COUN` and `DISP:TRAC:MODE` are writable, and the accepted `BAND 0.5` shrank the span to 20 kHz with the center unchanged (raw-SCPI probes, bench 2026-12-15) | the NAN tests (their reads run the lines) | §2, §3, §4 |
| M40 | The continuous sweep in `NAN`: `INIT:CONT ON` and the trace updated between reads; `INIT:CONT OFF` when already off is accepted and logs nothing (the −200 reads that followed it in probes 4–5 were stale entries of the preceding lines, M32) (raw-SCPI probes, bench 2026-12-15) | `AFshDeliversANetworkAnalyzerFrame` | §3, §5 |
| M41 | The window after a single measurement: the read-back after the `MEAS:FUNC:SEL S22` write showed a moved window in the frame test's two runs (100 kHz–2.05 GHz and 449.95 MHz–1.55 GHz); the S22 writes with no measurement in between left it (raw hardware-test recordings, bench 2026-12-15) | `AFshDeliversANetworkAnalyzerFrame`, `AFshWritesAndReadsBackTheNetworkAnalyzerSettings` (their select writes run it; the read-back follows the device) | §3 |
| M42 | The trace right after `INIT:CONT ON` in `NAN`: five empty `TRAC:DATA? TRACE1` replies over six queries and about 1.1 s before the data arrived, at the 5 s limit's re-ask (raw hardware-test recording, bench 2026-12-15) | `AFshDeliversANetworkAnalyzerFrame` (its watch runs the re-ask) | §2d, §3 |
| M43 | The trace register during the first sweep after `INIT:CONT ON` in `NAN` (raw-SCPI probes, bench 2026-12-18): empty replies for ~0.6 s, then short non-empty ones whose count follows the fill — at the span 3.22 GHz window with `SWE:TIME` 0.403 s reported: 0 values at t=0 and 0.55 s, 422 at 0.87 s, 631 at 2.17 s; the frame test's watch queried at T + 0.1 s and got 212 values (211 in another run). Each short reply is one `\n`-terminated line holding exactly the filled values (a raw capture read 5461 bytes with its one newline at the last byte, holding the 422 filled values), so the device answers the partial trace, not a read that cuts it; after the first fill the register stays at 631 and updates in place (no short reply in 80 s of queries) | `AFshDeliversANetworkAnalyzerFrame` (its watch re-asks) | §2d, §3 |
| M44 | The NAN window re-derives on every `SOUR:TG:AUTO ON` write (raw-SCPI probes, bench 2026-12-18): across consecutive cycles the span toggled between the full range and 100 MHz around the unchanged center, while twelve bare `*CLS;:INIT;*OPC` cycles left it and `FORM ASC`, `MEAS:FORM MPH` and `INIT:CONT OFF` each left it alone; this isolates M41's open question. The plugin queries `SOUR:TG:AUTO?` and writes only when the generator does not track, and the window goes back after such a write (§2d, M46) | the NAN tests (their measurements run the query and the write's restore) | §2d, §3 |
| M45 | The thru's depression (raw-SCPI and plugin probes, bench 2026-12-18): absolute minimum −15.78 dB at 1562.1–1563.8 MHz, fixed in absolute frequency over the 1500–1630, 1400–1700 and 1530–1600 MHz windows and unchanged between `BAND 10000` and `BAND 100000`, the spread the grid's step and the noise on a smooth depression; the original study's 48 single measurements over four windows and both paths found the same fixed depression (minimum ≈−15.7 dB against medians of −9.5 to −9.9 dB, 5.8–6.2 dB deep, the extent below 1 dB of the run's median 260–490 MHz as the window gives), the phase passing smoothly through it. The depth is the window's own: 1.85 dB below the 1500–1630 window's median (−13.94 dB), 39 MHz wide below it (1543.5–1582.3 MHz, 189 points). A measurement shows the depression only when its window contains the frequency: the plugin's flow holds the window (it queries `SOUR:TG:AUTO?` before any write, M46 — on the bench the query answered `1`, no write ran, the window reading back held before and after every measurement), so the thru test runs under the window it wrote — 950 MHz–1.05 GHz, no depression — and its spread reads 0.265–0.277 dB over ten consecutive runs; M37's 0.27 dB spread of 2026-12-15 shows no depression, its window not recorded. In `SAN` over 1500–1630 MHz no tracking-generator signal reached port 1 — the trace is the noise floor (median −97.4 dBm, minimum −109.2 dBm) — and the `SOUR:TG` commands are refused there (M28, M30), so the dip is not measurable in `SAN`; the Operating Manual has the tracking generator in DTF too. The cabling is to be checked | `AFshMeasuresTheThruOfTheTrackingGenerator` (its spread reads the window it runs under, which the flow holds — M46) | §3, §5 |
| M46 | The tracking generator's automatic state around its write (raw-SCPI probes, bench 2026-12-18, the thru test's settings 950 MHz–1.05 GHz): `SOUR:TG:AUTO?` answers `1` when the generator tracks and `0` when it does not, and leaves the window; every `SOUR:TG:AUTO ON` write re-derives the window — the span toggled between 100.00 and 100.02 MHz around the unchanged center over the writes (one read showed 100.01 MHz); `FREQ:STAR`/`FREQ:STOP` after it holds the written window exactly — the read-backs after the two cycles, the off case and the on-path write all read center 1.000000e+9 Hz and span 1.0000e+8 Hz (9.500000e+8 .. 1.050000e+9); `SOUR:TG:AUTO OFF` collapses the span to 0 and `TRAC:DATA? TRACE1` answers empty (1 byte), and `SOUR:TG:AUTO ON` from off re-derives the span to 100 MHz around the unchanged center | `AFshMeasuresTheThruOfTheTrackingGenerator`, `AFshDeliversANetworkAnalyzerFrame` (their measurements run the query; the scripted tests run the write's restore) | §2, §2d, §3 |
| M47 | The scalar mode's reachability (raw-SCPI probes, bench 2026-12-18): `MEAS:MODE SCAL` is refused with −221 `Settings conflict;Item 0 of MeasurementMode is n...` (the instrument truncates the message) in every order tried from a fresh `NAN` entry (the bench holds `SAN`): in the held state (`VECT`, `MPH`, `S12`), with the `MEAS1:`/`MEAS2:` suffixes, with the full word `SCALar`, after `SOUR:TG:AUTO OFF`, after `MEAS:FUNC:SEL S22`, after the refused `S11`/`S21` selections, after `MEAS:FORM MAGN`, with the sweep running (`INIT:CONT ON`) and after a completed single measurement; `MEAS:MODE?` stays `VECT` throughout and `MEAS:MODE VECT` is accepted with no error. The bench options `K40,K42,K43,K15,K16` (M29): K42 is the vector measurements; K45 the vector voltmeter and K41 distance-to-fault are absent; the manual names no option gating `SCALar` | none (the probe only) | §2, §3, §4 |

### Unit tests (suite `Fsh`, `rfbench_ut_fsh`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/fsh/` with `src/` (one file per concern: `fsh_device.cpp`, the open
  and the discovery seam, `scpi.cpp`, `schema.cpp`, `values.cpp`, `read.cpp`, `write.cpp` with `commands.cpp`, `acquire.cpp` with `trace_read.cpp` and `nan_acquire.cpp`, `markers.cpp` for the actions, and `plugin.cpp`), the public header
  `src/include/rfbench/plugins/fsh/fsh_device.hpp`, the private header `src/include_private/fsh_internal.hpp`, `tests/ut_fsh.cpp`, `tests/hw_fsh.cpp`, `tests/conformance.cpp` (the conformance suite on the replayed sessions, `rfbench_conformance_fsh`, label `conformance`), `tests/data/`.
- **Recordings.** `tests/data/<HardwareTest>.jsonl` is a copy of the file that hardware test recorded; `<HardwareTest>.<edit>.jsonl` when a second edit of it is needed.
  Every file is recorded by its hardware test with the queries that test sends — the 27-field settings query and the
  twelve-value status poll in the spectrum tests, the network analyzer's eleven-field settings query and the thirteen-value
  poll in the network analyzer tests; the edits
  below are applied to those files. `AFshSweepsOnce` is a continuous-mode session; the `.late` and `.lostreply` edits hang on the single-measurement session
  `AFshSweepsInZeroSpanAndWithAnAverage`. In `AFshSweepsOnce.quiet` 5 quiet lines sit between the first `TRAC:DATA? TRACE1` write and its reply's `rx`.
  Allowed edits: (a) `{"dir":"quiet"}` lines (each times out one read: a 50 ms `Scpi::read_reply` slice consumes six quiet lines — five 10 ms parts and the final
  0 ms read; the continuous trace block is read from
  the stream directly in 50 ms `read_until("\n")` slices, where one quiet line times out a whole chunk read — a chunk is recorded as one `rx` line and quiet lines
  sit between the chunks, or before the block when it arrives as one `rx`); (b) deleting
  unanswered `INST?` polls of a mode switch beyond the first two (each kept one costs 1 s); (c) the one reply edit of `AnFshPollsStatusAtItsInterval`; (d)
  `AFshOpens.notransducers` sets the two `SEL?` replies of the open and of the read of every id to `""` and removes the state line that follows each — the bench holds a
  selection, and the edit is the state with nothing selected, which proves the open sends no query that hangs (§3); (e)
  `AFshOpens.catalogchange` drops `HE200A-500-3000` from the read of every id's `MMEM:CAT?` reply and keeps it in the open's — the catalog the refresh read no longer
  names the selected file, so the read reports the label as the device answered it (§3); (f) `AFshOpens.gpson` sets the `GPS?` field of every GPS state reply to
  `1` and leaves `CONN?` at `0` — the bench's on state without a GPS receiver; (g) `AFshOpens.gpsfix` is (f) with `CONN?` `1` and, after every state reply, the
  position line as its `tx` and the scripted reply `1;48,7,40.0;11,36,46.2;554.1;8;LOW` — the on-and-connected state with a fix, which the bench cannot reach;
  (h) `AFshSweepsOnce.gpsfix` is the edit of (g) applied to `AFshSweepsOnce`, at its one state reply (the open); (i)
  `AFshContinuousStatusPollSeesADisplayChange.gpspoll` edits only the status poll replies of that recording: the state fields of every poll reply become `1;1;1`
  and after every poll reply the position line and its reply are inserted, while the open's state reply stays at the receiver-off `0;0;1` with no position line
  after it — the watch's first poll is the one that finds the receiver on and connected; (j) `AFshOpens.singlegpsfix` keeps the open's state reply at the receiver-off
  `0;0;1` and sets only the single-measurement poll's state reply to `1;1;1`, with the position line and its reply inserted after it — that recording's one poll is the
  one that finds the receiver on and connected; (k) `AFshOpens.gpsfix.lostfix` keeps the open's position reply with the fix and sets the position replies of the
  later reads and polls to the no-fix `0;0,0,0.000;0,0,0.000;0.0;0;INS`. Replay requires
  every write to equal the next `tx` line, so a test that ends without `Error` proves the plugin sent the recorded lines.
  The three network analyzer recordings — `AFshSwitchesToTheNetworkAnalyzerAndBack`, `AFshWritesAndReadsBackTheNetworkAnalyzerSettings`
  and `AFshDeliversANetworkAnalyzerFrame`, each recorded by its hardware test — follow the same rule; their mode switches'
  unanswered `INST?` polls are cut by edit (b) as the open's are.
- **The scripted FSH.** The tests of the mode flows that no hardware session holds (the open in `NAN`, a front-panel mode change, a write of the mode the device already holds, a `CAL:STAT?` of `APPR`) run on
  `FakeFsh` in `ut_fsh.cpp`: a stream that follows `INST` and `FORM`, answers the error queue, the traces and every query of the recording `AFshOpens`, and the network analyzer's queries with a 1 GHz center, a 100 MHz span and
  the transmission selection; a test changes its mode or answers through the shared state.
- **The recordings of 2026-12-14.** Of the seventeen bases, eight are re-recordings of that evening; the nine that the
  re-recording run did not reach keep their older recordings upgraded in place — the settings query line replaced by the 27-field one and every settings reply given the five
  fields the device answers at its bench state, the values the re-recorded `AFshOpens` session shows, the device having
  never been written those settings. The recordings `AFshWritesAndReadsBackTheMinorSettings` and
  `AFshReadsTheDeviceMarkerResults` come from the 2026-12-14 evening bench.
- **Calls.** A replay test opens with `open_fsh` on the replay stream and makes its hardware test's `Device` calls in the same order with the same `FshOptions`, up to its
  checks; calls that send nothing may be added. A spy `Stream` in `ut_fsh.cpp` wraps the replay and logs every write and reply; "sent" means its log.
- **Stop points.** The `Progress` double returns a stop reason at the first stop check after the spy logged the k-th write of a command, k counted from the `INIT` write (or from the start of the call);
  it logs the time of every stop check. Hardware tests end each `acquire` with `idle` once they have the frames they expect, so no recording has an unread `INIT`.
- Pure functions and discovery need no recording; discovery uses a loopback TCP server in `ut_fsh.cpp` on an ephemeral port that answers `*IDN?` and counts connections.

| Test | Recording, edit | Setup and expected outcome |
| --- | --- | --- |
| `TheFshModuleLoads` | none | `PluginLibrary::load` of `rfbench_plugin_fsh`; `discover` of an empty context lists nothing |
| `AnFshAddressIsParsedOrRejected` | none | `h` → port 5555, `h:6000` → 6000; empty host, `h:`, `h:x`, `h:0`, `h:65536`, `a:b:c`, `fsh:h?speed=2` → `invalid_argument` |
| `AnIdnReplyIsAnFshOnlyForTheFourModels` | none | the bench reply holds; `Keysight Technologies,N9320B,CN0000,A.01`, `Rohde&Schwarz,FSH20,1` and `Rohde&Schwarz,FSH5,1,V1` do not |
| `AStatusNumberOutsideTheRegisterRangeIsADeviceError` | none | `fsh_flags` of a reply with a number outside the register range (four cases) → `device_error` |
| `FshRepliesOfAnotherShapeAreDeviceErrors` | none | `parse_fsh_settings` of the §2 example with 26 fields, `x` in field 1, `XYZ` in field 7, `XYZ` in field 17, `VID` in field 17 (the manual's fourth source), `x` in field 21, `XYZ` in field 22, `x` in field 23, `x` in field 24, `XYZ` in field 25, `x` in field 26 and `x` in field 27 → `device_error` except `VID`, which parses; 630 trace values and `SYST:POW:STAT?` `150` → `device_error`; `parse_fsh_real32_trace` of a reply with another header, a byte count other than 2524 and a length other than 2531 bytes → `device_error`; `fsh_flags("1024;4")` both flags, `"16;0"` uncalibrated only, `"0;0"` none; `parse_fsh_poll("1024;4;-30;100;DBUV;0;0;1;IMM;POS;50.000000;INT")` both flags, −30 in the level unit, 100 dB, unit `DBUV`, state `0;0;1`, source `IMM`, slope `POS`, impedance 50 and reference `INT`, and `VID` in field 9 parses; eleven fields, no number in field 3, no unit in field 5, a `2` in field 6, `XYZ` in field 9, `x` in field 11 and `XYZ` in field 12 → `device_error`; `parse_fsh_transducer_catalog` of a reply with the bench's fields (names with spaces, `pritrd`, `sectrd`, `isotrd`) parses to its files, and a one-field reply, a field count after the disk numbers that is no multiple of nine and a non-number size → `device_error`; `parse_fsh_gps_state` of the bench's `0;0;1` parses, of two fields, a `2` in the first field, a non-number in the first and a non-number in the third → `device_error`; `parse_fsh_gps_position` of the scripted `1;48,7,40.0;11,36,46.2;554.1;8;LOW` parses to the fix `low`, the decimal degrees 48.127778 and 11.612833, the altitude 554.1 and the satellites 8, and of a scripted `0;0,0,0.000;0,0,0.000;0.0;0;INS` to the fix `none` with no coordinate; of five fields, a `VAL?` of `2`, a coordinate of two parts, a coordinate with a non-number minute, a non-number altitude, a non-number satellite count and the qualities `XYZ` and `LOWX` → `device_error`; `parse_fsh_nan_settings` of the §2 NAN example parses to its fields, and of twelve fields, a non-number in field 1, 3, 9 or 11, `XYZ` in field 7, `S33` in field 8, a `2` in field 10 and a `2` in field 11 → `device_error`; `parse_fsh_nan_poll` of the two flags plus the eleven fields parses to the flags and the settings, and of twelve fields, a non-number in field 1 and a flag of `4294967296` in field 2 → `device_error` |
| `AnFshAtAConfiguredAddressIsDiscovered` | loopback | one entry: label `R&S FSH20`, serial `120655/030`, `in_use` false; the server got only `*IDN?`; `fsh:LOCALHOST:<p>` and `fsh:localhost:<p>` together: one entry, one connection |
| `AConfiguredAddressThatIsNoFshOrSilentIsNotListed` | loopback | Keysight reply, closed port, silent server (deadline now + 1 s): nothing listed; returns within deadline + 0.2 s |
| `AnOpenFshIsListedInUseWithoutConnecting` | loopback | address in `context.open`: `in_use` true, label `R&S FSH`, zero connections |
| `DiscoveryTouchesNoOtherPluginsAddress` | loopback | configured `tinysa:/dev/x`, `sim:analyzer`: no entry, zero connections |
| `AnFshOnUsbIsListedWithoutConnecting` | none | `UsbDevice{0x0aad, …, product "FSH20"}` → `fsh:172.16.10.10`, `R&S FSH20 on USB`; vendor 0x0483 or product `FSH5` → nothing |
| `AnotherInstrumentFailsOpen` | loopback | `Driver::open("fsh:127.0.0.1:<p>")` against the Keysight reply: `unsupported`, the §2b message; the server got only `*IDN?` |
| `AnFshCoercesThePointsToTheOnesItSweeps` | `AFshOpens` | `sweep.points` 101 is `coerced` to 631 and `max_input_level` `rejected` with `read-only`; nothing is sent |
| `TheProductWaitsFiveSecondsForAReply` | none | the default `FshOptions`: `reply_limit` 5 s, `poll_interval` 20 ms, `mode_reply_wait` 1 s |
| `AnFshOpens` | `AFshOpens` | label `R&S FSH20 (V3.50)`; `options` `K40,K42,K43,K15,K16`; `mode` `analyzer`; `continuous` true; sequence 1; `read({})` has every readable id, `battery_percent` `monostate` on mains |
| `AnFshOpenSendsNoResetCommand` | `AFshOpens` | the spy's open writes begin with the classified head of §2b — `*IDN?`, `*OPT?`, `*CLS`, `INST?`, the settings query, the power queries, the transducer catalog reads and the GPS state line (§2b step 7) — and no state-changing command besides the mode switch and the transducer catalog's directory writes the instrument needs (§2b step 4) |
| `AnFshCloseOfAnIdleDeviceWritesNothing` | `AFshOpens` | the destructor of an idle device writes nothing — no pending measurement, no `FORM REAL,32`, no sweeping (§2b) |
| `AnFshOpenedInNetworkModeStaysInIt` | scripted FSH | the open sends `*IDN?`, `*OPT?`, `*CLS`, `INST?`, the network analyzer settings query and the two power queries and no `INST` command; no `busy_until`; the schema's stream is `s_parameters`, `mode` `network_analyzer`; the write of `mode` `analyzer` then reads the transducer catalog and the GPS state line |
| `AnFshInAThirdModeFailsOpenAndIsNotSwitched` | scripted FSH | `INST?` answers `REC`: `device_error` with the mode message of §2d, no `INST SAN` |
| `AnFshWritesAndReadsBackEverySetting` | `AFshReadsBackEverySetting` | each write: outcome and value as the recorded read-back (M2 values); `changed` holds the read-back differences; the sequence rises by one for every write with an entry other than `continuous` or `mode` |
| `AnFshMaximumInputFollowsTheAttenuation` | `AFshReadsBackEverySetting` | `max_input_level` appears in `changed` as 20 and then 30 dBm |
| `AnFshSpanBeyondTheModelIsReportedAsTheFshAnswers` | same, its last write | `sweep.span` 30 GHz with `sweep.center` 433.92 MHz: per M2, `rejected` with the `Scpi::command` message and the center `applied`; no `Error` |
| `AnFshWriteAppliesEntriesInTheDocumentedOrder` | `AFshWritesEverySettingInOneWrite` | sent commands in the §2c order (`UNIT:POW DBUV` between `INST?` and the window, `FREQ:MODE SWE` before `FREQ:SPAN`/`FREQ:CENT`, §2b); results in request order |
| `AnFshWriteThePluginRefusesSendsNothing` | `AFshOpens` | after open, one write: `mode` `other` (`analyzer` and `network_analyzer` are writable — the mode switch of §2b — so the refused value is `other`), `options`, `foo`, `rbw` `"x"`, `unit.power` `DUVM`, `trigger.source` `"xyz"`, `gps.correction` `1.0`, `correction.transducer[1].select` `NOPE.pritrd`: all `rejected`, nothing sent |
| `AnFshWritesAndReadsBackTheDisplayRange` | `AFshWritesAndReadsBackTheDisplayRange` | write `display.range` 50: `applied`, the read-back 50; the write's settings-query read-back carries field 21 |
| `AnFshReadsTheLevelUnitAtOpen` | `AFshWritesAndReadsBackTheLevelUnit` | after the standard write, the read of `unit.power` has the value field 22 of the recording's settings replies holds (`DBM`); the schema's `ref_level` unit is `dBm` and `unit.power` carries the five choices with the symbols as `tag_value`s; the replay itself proves the open wrote no `UNIT:POW`, for every write must equal the next recorded line |
| `AnFshWritesTheLevelUnitAndTheSchemaChanges` | same | the hardware test's calls in its order: write `unit.power` `DBM` (the unit the session holds): `applied`, `schema_changed` false, the sequence rises by one (the write sent a command for a `shapes_data` parameter, §2c); its frame has the channel unit `dBm`; write `DBUV`: `applied` with the read-back `DBUV`, `schema_changed` true, the schema's `ref_level` unit `dBµV` and its range −13.01 to 136.99 (the dBm range + 106.99, §4), `changed` carries `ref_level` 76.99 (M11); its frame has the channel unit `dBµV`, `unit.power` in the provenance, the write's settings sequence, and its median within 3 dB of the dBm frame's median plus 106.99; write `DBMV` (to keep the replay in the recording's order), then `V`: the schema's `ref_level` unit `V` and its range 2.236e-7 to 7.071 (the linear conversion of −120 and 30 dBm, §4) |
| `AnFshTransducerCatalogIsReadAtOpen` | `AFshSelectsAndSwitchesATransducerFactor` | the open sent the §2b step-6 read in its order (`MMEM:CDIR?`, `MMEM:CDIR '\Public\Transducers'`, `MMEM:CAT?`, `MMEM:CDIR '\Public'`, `SEL?` ×2, the state line) and then the GPS state line (§2b step 7), and no position query while the receiver is off; the schema's `.select` choices are the catalog's `pritrd`/`sectrd` names — id `<name>.<ext>`, label `<name>` — and the five `isotrd` files are in neither list; the targeted read of the transducer ids sends the state queries only — no `MMEM` in its writes |
| `AnFshFullReadReReadsTheTransducerCatalog` | `AFshOpens.catalogchange`, (e) | the read of every id sends the settings and power queries, then the §2b step-6 read in its order (`MMEM:CDIR?`, `MMEM:CDIR '\Public\Transducers'`, `MMEM:CAT?`, `MMEM:CDIR '\Public'`, `SEL?` ×2, the state line), then the GPS state line (§2b step 7), and holds the six transducer ids; the selection is matched against the catalog that read got — the refresh's reply drops `HE200A-500-3000`, so `[1].select` reads back as the label the device answered while `[2].select` stays `FSH-Z38.sectrd` |
| `AnFshOpensWithNothingSelectedSendsNoStateQueries` | `AFshOpens.notransducers`, (d) | the open with both `SEL?` replies `""` sent no `CORR:TRAN…:STAT?` or `…:UNIT?` (the spy's writes hold none); `.state` false, `.select` and `.unit` no value; a `.state` write is `rejected` and sends nothing (§2c) |
| `AFshSelectsATransducerFactorAndSwitchesItOn` | `AFshSelectsAndSwitchesATransducerFactor` | the hardware test's calls in its order: the targeted read holds the found values; the `.select` write `applied` with the written file name read back and `schema_changed` false (the axis stands); the combined write all `applied`, the commands sent `SEL` → `ON` → `UNIT:POW DUVM` (§2c order, the request's reverse), `schema_changed` true, `changed` carrying the shifted `ref_level` and `unit.power` (M14); the schema's `unit.power` choices `DUVM`, `V_M`, `W_M2` and `ref_level` unit `dBµV/m` with no range; the frame's channel unit `dBµV/m` and the six transducer ids in the provenance; the `[1].state` false write restores the axis and the five choices; the secondary select, on and off `applied` with the axis untouched; the found selection, state and unit go back |
| `AnFshWindowWithStartAboveStopIsCoerced` | `AFshCoercesAWindowWithStartAboveStop` | write `sweep.start` above `sweep.stop`: the entries `coerced`, `FREQ:SPAN 10.000` and `FREQ:CENT` sent with the window collapsed onto the written edge (span 10 Hz); write `sweep.stop` below `sweep.start`: coerced likewise; the read-back equals the collapsed window |
| `AnFshContinuousStatusPollReportsADisplayChange` | `AFshContinuousStatusPollSeesADisplayChange` | replay with the test's `status_interval`: the poll that reads the changed `DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?` values reports `changed` with `ref_level` 66.99 (−40 dBm converted, M11), `display.range` and `unit.power` `DBUV`, the sequence raised by one (`ref_level` and `unit.power` are `shapes_data`) and one `schema_changed`; the frame of that watch carries the channel unit `dBµV`; the next poll, unchanged, reports nothing |
| `AnFshOpenWithTheReceiverOffSendsNoPositionQuery` | `AFshOpens` | the open's writes end with the GPS state line (§2b step 7) and hold no position query; `gps.receiver` false, `gps.correction` the state line's third field, `position.fix` `none`, the coordinates and the satellites without a value; the read of every id holds the same |
| `AnFshOpenWithTheReceiverOnAndNoConnectionSendsNoPositionQuery` | `AFshOpens.gpson`, (f) | the open and the read of every id send the state line and no position query; `gps.receiver` true, `gps.correction` as the reply holds it, `position.fix` `none`, the coordinates and the satellites without a value |
| `AnFshOpenWithTheReceiverOnAndConnectedReadsThePosition` | `AFshOpens.gpsfix`, (g) | the open sends the state line and then the position line; `position.fix` `low`, `position.latitude` 48.127778, `position.longitude` 11.612833, `position.altitude` 554.1, `position.satellites` 8; the read of every id sends both lines again |
| `AnFshPollSendsNoPositionQueryWhileTheReceiverIsOff` | `AFshContinuousStatusPollSeesADisplayChange` | the watch's polls write the twelve-value line and no position query; no `changed` entry holds a position id |
| `AnFshPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected` | `AFshContinuousStatusPollSeesADisplayChange.gpspoll`, (i) | every poll writes the twelve-value line and then the position line; the first poll's `changed` carries `gps.receiver` true and the five position ids with the scripted values, and the sequence stands |
| `AnFshSingleMeasurementPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected` | `AFshOpens.singlegpsfix`, (j) | the single-measurement poll writes `INST?`, the settings query, the power queries, the GPS state line and then the position line, and no other position query; its `changed` carries `gps.receiver` true and the five position ids, and the sequence stands |
| `AnFshReadResetsThePositionCopyWhenTheFixIsLost` | `AFshOpens.gpsfix.lostfix`, (k) | the first read of every id holds the fix (`low`, the coordinates, the satellites); the next read, whose position reply is `VAL?` `0`, resets the copy: `position.fix` `none`, the coordinates and the satellites without a value |
| `AnFshWritesTheReceiverSwitchAndReadsItBack` | `AFshSwitchesTheGpsReceiverAndReadsBackItsState` | the write of `gps.receiver` sends the `SYST:POS:GPS` command the recording holds (the opposite of the found state), the state line read-back and no settings query, is `applied` with the read-back and `changed` carrying the switch; the write of the found state goes back the same way; the sequence never rises and no measurement is dropped |
| `AnFshFrameProvenanceCarriesThePositionWithAValidFix` | `AFshSweepsOnce.gpsfix`, (h) | the frame's provenance holds the five position ids with the values of (g): `low`, 48.127778, 11.612833, 554.1, 8 |
| `AnFshFrameProvenanceCarriesNoPositionValuesWithoutAValidFix` | `AFshSweepsOnce` | the frame's provenance holds the five position ids: `position.fix` `none`, the coordinates and the satellites without a value |
| `AnFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference` | `AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference` | one combined write of the four in the reverse of the §2c order: every §2c command sent in the order, every entry `applied` with the read-back, `changed` carrying the values, the sequence rising by one; the found values go back in one write and read back |
| `AnFshWritesAndReadsBackTheMinorSettings` | `AFshWritesAndReadsBackTheMinorSettings` | the hardware test's calls in its order: each of the five minor settings written alone — `applied` with the read-back, `changed` carrying it, the sequence rising by one for `freq.offset` and `trigger.level` (`shapes_data`) and not for `sweep.center_step`, `display.scale` and `display.ref_position`; one combined write applies all five in the §2c order (`FREQ:OFFS` and `FREQ:CENT:STEP` before the window, `display.scale` and `display.ref_position` after `display.range`, `trigger.level` between `trigger.source` and `trigger.slope`); the out-of-range writes are `rejected` with the recorded queue messages and keep the value (§2c); the found values go back and read back |
| `AnFshMarkerActionRefusesWhatItCannotRun` | `AFshReadsTheDeviceMarkerResults` | `run` of the three actions with `frequency` missing or no finite number: `Error{Code::invalid_argument}` naming the argument and sending nothing; under `sweep.span` 0 (the write the recording holds): `Error{Code::invalid_argument}` with `the marker actions need a frequency window`, nothing sent; an unknown action stays `invalid_argument` |
| `AnFshRunsTheFrequencyCounterAction` | `AFshReadsTheDeviceMarkerResults` | the hardware test's calls in its order: `run("frequency_counter", {frequency: 433.92 MHz})` writes the save line, `CALC:MARK1 ON`, `CALC:MARK1:X 433920000.000`, `CALC:MARK1:COUN ON`, `INIT:CONT OFF` (the `continuous` copy true), `*CLS;:INIT;*OPC`, the `*ESR?` polls and `CALC:MARK1:COUN:FREQ?` — a numeric answer lands as the result `frequency` in Hz, the sentinel `99.1e+36` is asked once more after 500 ms and lands as `std::monostate` — and then the restore: the marker state, the three function states and the distance as found, `INIT:CONT ON`; the spy's writes hold no `CALC:MARK1:COUN:FREQ?` while the counter is off (§3) |
| `AnFshRunsTheNoiseMarkerAction` | same | `run("noise_marker", ...)`: the sequence with `CALC:MARK1:FUNC:NOIS ON` and one `CALC:MARK1:FUNC:NOIS:RES?` after the sweep — the density in the level unit per Hz, the unit `""`, the sentinel as `std::monostate`; the restore as the counter's |
| `AnFshRunsTheNdbDownAction` | same | `run("ndb_down", {frequency, db: 6})`: `CALC:MARK1:FUNC:NDBD 6` and `CALC:MARK1:FUNC:NDBD:STAT ON` before the sweep; `CALC:MARK1:FUNC:NDBD:FREQ?` parses the two comma-separated frequencies into `left_frequency` and `right_frequency` and `CALC:MARK1:FUNC:NDBD:RES?` the bandwidth into `bandwidth`; each sentinel lands as `std::monostate`; the found distance and the states go back |
| `AnFshMarkerActionCancelledDuringItsSweepAbortsAndRestores` | same | `cancel` at the first stop check after the action's first `*ESR?` write: `Error{Code::cancelled}` within 50 ms; the spy's writes after it are `ABOR` and the restore writes only — no result query — and the device object destroys with nothing pending |
| `AnFshContinuousWatchWaitsForAnExternalTriggerAndDeliversNoFrame` | `AFshWaitsForAnExternalTriggerAndIsCancelled` | with `trigger.source` `external`: the watch's first call writes `INST?` and `INIT:CONT ON` and then no query while it waits; the reports say "waiting for trigger" with no fraction; the close cancel returns at once; no frame |
| `AnFshSingleMeasurementRunsUnderTheUsersTriggerSource` | `AFshWaitsForAnExternalTriggerAndIsCancelled` | the measurement's start writes `TRIG:SOUR EXT`, not `IMM`; while it waits the only writes are the `*ESR?` polls — no trace query, no unanswered query; no frame; the close cancel returns at once; the next targeted read answers with the four values, the source still `external` |
| `AnFshFrameProvenanceCarriesTheTriggerAndImpedanceAndReference` | `AFshSweepsOnce` | the frame's provenance holds `trigger.source` `free_run`, `trigger.slope` `rising`, `input_impedance` 50 and `clock.source` `internal` — the values the settings replies hold |
| `AnFshWritesTheImpedanceAndTheLevelsFollow` | `AFshWritesTheImpedanceAndTheLevelsFollow` | the 50 Ω frame's median and the 75 Ω frame's median differ by more than 1 dB (M17); the second frame's provenance carries `input_impedance` 75; the write `applied` |
| `AnFshContinuousSweepBecomesAFrame` | `AFshSweepsOnce` | sent after the window write: `INST?`, `INIT:CONT ON`, `FORM REAL,32`, the trace query — asked again while the device's trace is not ready (§2d step 4) — and `FORM ASC`, `INIT:CONT ON` (idle); 631 floats in dBm; `x` Hz equals the window; provenance has every `shapes_data` id; `time_start <= time`; flags false; no `*ESR?` and no `*CLS;:INIT;*OPC` anywhere; the call ends with `INIT:CONT ON` (idle) |
| `AnFshCloseDuringAContinuousWatchLeavesTheInstrumentSweeping` | `AFshSweepsOnce` | `close` at the first stop check after the first `TRAC:DATA? TRACE1` write: `cancelled`, the pending read is left as it is; destroying the device: the spy's last entries are the writes `FORM ASC` and `INIT:CONT ON` (the end of its watch, §2d) |
| `AnFshSweepInZeroSpanAndWithAnAverage` | `AFshSweepsInZeroSpanAndWithAnAverage` | each measurement armed with `single_sweep` as the hardware test does (a call that sends nothing): first frame: `x` in `s`, 0 to the sweep time; second: one `INIT`, one frame, provenance `average` and 4; two `INIT:CONT OFF` and two `TRIG:SOUR IMM` — the sweep state and the trigger source the user set, `free_run` on the bench (§2d) |
| `AnFshLongSweepReportsProgressAndNoBusy` | `AFshSweepOfTenSecondsReportsProgress` (no edit; every poll kept, the replay's pauses tied to the recorded counts) | phase 1: `report` fractions never decrease, ≤ 0.99; `busy_until` never called; the frame arrives |
| `AnFshPauseDuringAQueryReadsItsReply` | `AFshSweepsOnce.quiet` | `pause` at the first stop check after the first `INST?` write: the call returns `Ok`, and the spy's next entry is the reply `SAN` — the reply in flight is read, not left for the next query (§2) |
| `AnFshPauseDuringASweepLeavesItPending` | `AFshSweepsOnce.quiet`, (a) 5 lines between the first `TRAC:DATA? TRACE1` write and its reply's `rx` | `pause` at the first stop check after the first `TRAC:DATA? TRACE1` write (the block read has not started): the call returns `Ok` at once on the pause — it ran the step-3 wait (~120 ms at the recorded sweep time) before the write; next call: the spy's next entry is the reply's first read (the pending query is read, not re-written before its reply), the frame arrives after the device's trace is ready (§2d step 4); two `INIT:CONT ON` (the watch's start and the idle end of the resumed call, §2d); stop checks ≤ 50 ms apart |
| `AnFshCloseDuringASweepReturnsAtOnceAndTheDestructorOnlyAborts` | `AFshCloseDuringASweepReturnsWithin200Ms` | `close` after `*ESR?` k = 1: `cancelled` within 50 ms; destroying the device: the spy's last entry is the write `ABOR`, no read after it |
| `AnFshWriteDuringASweepAbortsItAndDropsTheFrame` | `AFshSweepOfTenSecondsReportsProgress` | phase 3: `ABOR`, `*CLS` sent before `BAND 10000`; sequence +1; `single_sweep` re-arms as the hardware test does; the next frame has the new sequence and `rbw` 10 kHz; no frame between |
| `AnFshWriteOfContinuousAndReadDuringASweepKeepIt` | same | phases 2 and 4: `read({})` returns values, no `ABOR`; the paused measurement's frame arrives with no second `INIT` |
| `AnFshWithContinuousOffMeasuresOnlyWhenArmed` | same | phase 4: `pause`; the write of `continuous` false keeps the pending measurement and its frame arrives; `acquire` with `continuous` false and not armed sends only `INST?` and returns `Ok`; after `single_sweep` one frame; the next call none |
| `AnFshPollsStatusAtItsInterval` | `AFshOpens.status`, (c) fields 10 and 22 of the status poll's settings reply set to `-20` and `DBUV` | first `acquire`: sent `INST?`, settings query, power queries and the GPS state line, and no position query while the receiver is off; `changed` has `ref_level` −20 and `unit.power` `DBUV` with sequence 2 and one `schema_changed`; second: only `INST?`, no `changed`. Plain `AFshOpens` (`AnUnchangedStatusReportsNothing`): first `acquire` reports no `changed` |
| `AnFshSweepOlderThanItsLimitReturnsATimeoutWithoutAbort` | `AFshSweepsInZeroSpanAndWithAnAverage.late`, (a) 150 quiet lines between the first measurement's first `*ESR?` write and its reply | `sweep_limit_floor` 0, T = read-back sweep time + 0.3 s (0.4 s at 0.1 s): `timeout` after 2T to 2T + 0.11 s — the limit fires while the quiet lines are still being consumed; no `ABOR` in the spy before the device is destroyed |
| `AnFshReplyLostAfterTheStatusQueryEndsTheMeasurement` | `AFshSweepsInZeroSpanAndWithAnAverage.lostreply`, (a) 800 lines after the first measurement's `STAT:QUES?` write | first `acquire`: `timeout` after 5 s to 5.2 s; second `acquire`: its first write is `INST?` (no `*ESR?` poll) |
| `AnFshSettleTimeoutAfterTheStatusQueryEndsTheMeasurement` | same `.lostreply` | a `pause` at the first stop check after the `STAT:QUES?;:STAT:QUES:POW?` write leaves the measurement pending; the `read` settles the awaited reply and returns `timeout` after 5 s to 5.2 s; the next `acquire`'s first write is `INST?` — the measurement ended with the flags reply, no `*ESR?` poll |
| `AnFshModeSwitchEntersTheNetworkAnalyzer` | `AFshSwitchesToTheNetworkAnalyzerAndBack`, (b) | the write of `mode` `network_analyzer`: `INST?`, `INST NAN`, the `INST?` polls, `*CLS`, the network analyzer settings query; one `busy_until` "switching to the network analyzer", then `not_busy`; `schema_changed`, the sequence raised by one; `read({})` holds the NAN ids and no spectrum id; the write back is `applied` with the spectrum schema |
| `AnFshNetworkAnalyzerSettingsWriteAndReadBack` | `AFshWritesAndReadsBackTheNetworkAnalyzerSettings`, (b) | the hardware test's calls in its order: the standard NAN write's commands in the §2c order (`SOUR:TG:POW` first, then `FREQ:STAR`/`FREQ:STOP` in the valid order, then `BAND`, `MEAS:FUNC:SEL`), every entry `applied` or `coerced` with the read-back — the level −23.5 `coerced` to −24 (M33), the 50 kHz start `rejected` with the recorded queue message (M36); the select change a schema change with the stream's channels following; the found values go back and read back |
| `AnFshRefusesTheNetworkAnalyzerIdsInTheAnalyzerMode` | `AFshOpens` | a write of `if_bandwidth`, `generator.level`, `s_parameters.select` and `calibration.active` in `SAN`: each `rejected` 'the analyzer mode does not offer it', nothing sent, the sequence unchanged |
| `AnFshRefusesTheSpectrumIdsInTheNetworkAnalyzerMode` | `AFshWritesAndReadsBackTheNetworkAnalyzerSettings`, (b) | a write of `rbw`, `ref_level`, `unit.power`, `trigger.source`, `correction.transducer[1].state`, `gps.receiver` and a marker action in `NAN`: the entries `rejected` with `the network analyzer mode does not offer it` (the action `the device marker results need the analyzer mode`), nothing sent for them |
| `AnFshDeliversANetworkAnalyzerFrame` | `AFshDeliversANetworkAnalyzerFrame`, (b) | the hardware test's calls in its order: the setup (`FORM ASC`, the `SOUR:TG:AUTO?` query — the recording answers `1`, so no `SOUR:TG:AUTO ON` write runs — `MEAS:FORM MPH`, `INIT:CONT OFF`), `*CLS;:INIT;*OPC`, the `*ESR?` polls, the flags line, `CAL:STAT?`, `TRAC:DATA? TRACE1` and `TRACE2`; the frame of the stream `s_parameters`, the channel `s12`/`s22` per the selection, 631 finite complex values from the recorded magnitude and phase (`std::polar` of the §2d formula), `x` the window in Hz, the provenance with the `shapes_data` ids, the flags; a sentinel reply a `device_error`; the `continuous` true pass: the setup (`FORM ASC`, the `SOUR:TG:AUTO?` query, `MEAS:FORM MPH`), `INIT:CONT ON`, the 13-value poll (due at once after the open), the trace queries per pass and `INIT:CONT ON` at the idle (§2d) |
| `ANetworkAnalyzerWatchAsksAgainAfterAShortTraceReply` | scripted FSH | the watch's first `TRAC:DATA? TRACE1` reply short (212 values): asked again within the 5 s limit, one complete frame, `TRACE2` asked once |
| `ANetworkAnalyzerMeasurementKeepsTheWrittenWindowWhenTheTrackingGeneratorWriteReDerivesIt` | scripted FSH | `SOUR:TG:AUTO?` answers `0` and the `SOUR:TG:AUTO ON` write re-derives the window: the measurement queries, writes, puts `FREQ:STAR`/`FREQ:STOP` back and reads the settings back before the sweep; the frame's `x` and the device's window are the written 950 MHz–1.05 GHz |
| `ANetworkAnalyzerMeasurementsSkipTheTrackingGeneratorWriteWhenItAlreadyTracks` | scripted FSH | `SOUR:TG:AUTO?` answers `1`: two measurements each query the generator and neither writes `SOUR:TG:AUTO ON`; the window stays the written one |
| `ANetworkAnalyzerMeasurementFailsWhenTheFSHDoesNotHoldTheWindowBack` | scripted FSH | `SOUR:TG:AUTO?` answers `0`, the `SOUR:TG:AUTO ON` write re-derives the window and the FSH does not hold the window back: the measurement fails with a `device_error` naming the window, no frame |
| `ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorQueryGetsNoReply` | scripted FSH | `SOUR:TG:AUTO?` gets no reply: the measurement fails with an error naming the query, no `SOUR:TG:AUTO ON` or window write, no frame |
| `ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorAnswersNeitherZeroNorOne` | scripted FSH | `SOUR:TG:AUTO?` answers `2`: `device_error` 'not 0 or 1', no `SOUR:TG:AUTO ON`, no frame |
| `ANetworkAnalyzerMeasurementSkipsTheRestoreWhenTheSpanReadsZeroAndReportsTheWindow` | scripted FSH | the instrument holds start = stop and `SOUR:TG:AUTO?` answers `0`: no window write, one frame under the window the generator write re-derived, `sweep.start` reported in `changed` with a higher sequence |
| `AModeCheckThatFindsTheNetworkAnalyzerRebuildsTheSchema` | scripted FSH | a front-panel `SAN` to `NAN` change found by the watch's mode check: `schema_changed`, the schema's stream `s_parameters` with the channel `s12`, the first frame on `s12` with the window 950 MHz to 1.05 GHz and the provenance of the network analyzer's ids |
| `AModeCheckThatFindsTheAnalyzerRebuildsTheSchemaAndAsksOnce` | scripted FSH | the way back, `NAN` to `SAN` at the start of a call: the spectrum schema, and `INST?` once in the whole call (§2d) |
| `AWriteOfTheModeTheDeviceAlreadyHoldsReportsTheChange` | scripted FSH | the plugin holds `analyzer`, the device answers `NAN`, `mode` `network_analyzer` is written: no `INST NAN`, `schema_changed`, the report's `changed` holds the network analyzer values read from the device |
| `AWriteThatSwitchesTheModeAndEditsTheWindowPlansFromTheTargetMode` | scripted FSH | `mode` `network_analyzer` with `sweep.start` 950 MHz right after the open in `SAN`: `FREQ:STAR` only, no `FREQ:STOP` (the stop stays the device's 1.1 GHz) |
| `ASpectrumWatchAfterANetworkAnalyzerAcquireSetsItsFormatAgain` | scripted FSH | a spectrum watch paused in `REAL,32`, a network analyzer acquire, the spectrum watch again: it writes `FORM REAL,32` and `INIT:CONT ON` again |
| `ACalibrationStateThatChangesAfterAMeasurementIsReported` | scripted FSH | a single network analyzer measurement whose `CAL:STAT?` answers `APPR`: `changed` carries `calibration.active` `approximated` with a sequence above the frame's |
| `NoFshRecordingContainsAnUnlistedCommand` | every file in `tests/data` | each `tx` line is a command of §2 (the list holds `INIT:CONT ON`, `FORM REAL,32`, `DISP:TRAC:Y`, `UNIT:POW `, `TRIG:SOUR `, `TRIG:SLOP `, `INP:IMP `, `ROSC:SOUR `, the twenty-seven-field settings query, `FREQ:OFFS `, `FREQ:CENT:STEP `, `DISP:TRAC:Y:RPOS `, `DISP:TRAC:Y:SPAC `, `TRIG:LEV:VID `, the twelve-value continuous status poll, the `MMEM:CDIR?`/`MMEM:CDIR `/`MMEM:CAT?` and `CORR:TRAN…` commands of §2b step 6, the GPS state and position lines and `SYST:POS:GPS ` of §2b step 7 and the `CALC:MARK1…` marker commands, the save line and the `INIT:CONT OFF`/`ON` of the marker actions of §2c, and as well the eleven-field network analyzer settings query, the thirteen-value NAN status poll, `INST NAN`, `FREQ:STAR `, `FREQ:STOP `, `MEAS:FUNC:SEL `, `SOUR:TG:POW `, `SOUR:TG:AUTO ON`, `SOUR:TG:AUTO?`, `MEAS:FORM MPH`, `CAL:STAT?` and `TRAC:DATA? TRACE2` of the network analyzer mode) and none of "never send" — the forbidden `SOUR:` prefix excepted for `SOUR:TG:POW `, `SOUR:TG:AUTO ON` and `SOUR:TG:AUTO?`, and `INST ` excepted for `INST NAN` |
| `ATraceHostSeesEveryExchange`, `AHostBelowTraceSeesNoExchange` (suite `FshTrace`) | `AFshOpens` | a host that keeps `trace` sees `> ` and `< ` lines; a host below `trace` sees no traffic line |

### Hardware tests (suite `FshHardware`, `rfbench_hw_fsh`)

- `TIMEOUT 120`; the basic tier carries the label `hardware` (the runner test `hardware;hw_long`), the advanced test
  `hardware_rf`; four `gtest_discover_tests` calls, the same negative-filter pattern as `plugins/tinysa/CMakeLists.txt`. Each test skips unless
  `RFBENCH_HARDWARE=1` and `RFBENCH_FSH_HOST` are set, and a test whose FSH does not answer `*IDN?` within 5 s of the fixture's probe skips with a message
  naming it; the address is `fsh:$RFBENCH_FSH_HOST`. Tests connect a `TcpSocket`, wrap it with `record` into
  `$RFBENCH_RECORD_DIR/<test>.jsonl` when that is set, and call `open_fsh` with `status_interval` 1 h unless stated.
- **Standard write** after open, one write, in the recording: `sweep.center` 433.92 MHz, `sweep.span` 2 MHz, `rbw.auto` false, `rbw` 30 kHz, `vbw.auto` true,
  `trace[1].mode` `clear_write`, `trace[1].average_count` 1, `ref_level` −30 dBm, `attenuation.auto` false, `attenuation` 10 dB, `preamp` false, `sweep_time.auto` true
  (0.02 s read back). A write returns within 15 s, a `mode` write within 18 s (the plugin's mode-switch limit; the bench's switch takes 3.7–15.97 s, M31), a read within 3 s.
- **Standard NAN write** after the mode switch, one write: `sweep.start` 950 MHz, `sweep.stop` 1.05 GHz, `if_bandwidth` 10 kHz,
  `s_parameters.select` `transmission`, `generator.level` −20 dBm (the tracking generator at the bench rule's level; the sweep's own stimulus).
  A write returns within 15 s, a `mode` write within 18 s (M31), a read within 3 s.

Every test but two is basic: it needs only the FSH at `RFBENCH_FSH_HOST`. The advanced tests `AFshSweepsOnceSeesTheNoiseFloor` and
`AFshMeasuresTheThruOfTheTrackingGenerator` need the setup `fsh_input_10db` and skip unless `RFBENCH_RF_SETUP` names it; the noise comparison is the advanced test `AFshNoiseMarkerAgreesWithTheLayerTwoNoiseMarker` in the server's layer-2 hardware test
(below the table).

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `AFshIsDiscoveredAndIdentified` | basic | `discover` with `configured = {address}`: one entry, label starts `R&S FSH20`, serial non-empty; `Driver::open(address)` succeeds; while open, a raw second connection sends `*IDN?`: reply or refusal logged, then a `read({})` on the open device succeeds (M5) |
| `AFshOpens` | basic | `status_interval` 1 s: write `mode` `analyzer` through the plugin first (the test writes the state its assertion needs); label `R&S FSH20 (<firmware>)`; `mode` `analyzer`; `sweep.points` 631; `read({})` has every readable id; write `continuous` false; after 1.1 s `acquire` returns `Ok`, then `acquire` once more returns `Ok` |
| `AFshInNetworkModeOpensInTheNetworkAnalyzerMode` | basic | raw `TcpSocket`: `INST NAN`, `INST?` every 0.5 s until `NAN` (≤ 20 s), `SOUR:TG:POW -40`, close; `open_fsh`: open returns within 5 s (no mode switch), `mode` `network_analyzer`, the first stream `s_parameters` |
| `AFshSweepsOnce` | basic | standard write (continuous stays true); `acquire` until one frame — the continuous mode: `INIT:CONT ON`, `FORM REAL,32`, one sweep time + 100 ms, `TRAC:DATA? TRACE1` (asked again while the device's trace is not ready, §2d step 4), idle: `FORM ASC`, `INIT:CONT ON`: 631 finite levels, `x` equals the window, flags false; duration logged; the noise-floor assertion is `AFshSweepsOnceSeesTheNoiseFloor`'s |
| `AFshSweepsOnceSeesTheNoiseFloor` | `hardware_rf`, `fsh_input_10db` | the standard write and one frame as `AFshSweepsOnce`; the median below −80 dBm (a recorded trace: −99 to −90 dBm, median −94.4) — an assertion on what the RF input sees, so the test runs only when `RFBENCH_RF_SETUP` names the setup `fsh_input_10db` (port 2 through the 10 dB attenuator into port 1, tracking generator off) and skips without it |
| `AFshSweepsInZeroSpanAndWithAnAverage` | basic | standard write, `continuous` false, `sweep.span` 0, `sweep_time.auto` false, `sweep_time` 0.1 s, `single_sweep`: one frame, `x` in `s`, 631 values; then `sweep.span` 2 MHz, `sweep_time.auto` true, `trace[1].mode` `average`, count 4, `single_sweep`: one frame, provenance has both (M3, M6) |
| `AFshReadsBackEverySetting` | basic | standard write; one write per entry, each read back: center 433.5 MHz; span 4 MHz; start 433 MHz; stop 435 MHz (the window ends at 433–435 MHz); RBW 30 kHz, 4 kHz; `rbw.auto` true, a lone RBW 100 kHz, `rbw.auto` false; VBW 10 kHz; `vbw.auto` true, false; `ref_level` −30; offset 3, 0; attenuation 10, 7; `attenuation.auto` true, a lone attenuation 10, false; preamp true (attenuation range: also 40 dB), false; `sweep_time` 0.0001, 0.001, 0.01 s (manual minimum), 0.5 s; `sweep_time.auto` true; every detector, then every trace mode each preceded by detector `neg_peak` (M8); count 4; `continuous` false, true; `mode` `analyzer`; last: `sweep.center` 433.92 MHz with `sweep.span` 30 GHz; outcomes logged (M1–M3, M8, M9) |
| `AFshWritesEverySettingInOneWrite` | basic | one write: the standard entries with `vbw.auto` false, plus `vbw` 10 kHz, `detector` `rms`, `ref_level.offset` 0, `unit.power` `DBUV`, `mode` `analyzer`, `continuous` true, in the reverse of the §2c order: all `applied` or `coerced`, and `schema_changed` when the written unit differs from the one found; then the unit found at the start and `ref_level` −30 go back |
| `AFshSweepOfTenSecondsReportsProgress` | basic | standard write, `continuous` false, `sweep_time.auto` false, `sweep_time` 10 s; every measurement is armed with `single_sweep`. Phase 1: one frame after 0.5–1.5 × T; ≥ 10 `report`s, non-decreasing, ≤ 0.99; no `busy_until`; `*ESR?` latencies logged (M4). Phase 2: `pause` 2 s after `INIT`; `read({})` within 3 s (M7); `acquire`: that frame arrives. Phase 3: `pause` 2 s after `INIT`; write `rbw` 10 kHz within 5 s, sequence +1; `single_sweep`; `acquire`: the first frame has the new sequence and `rbw` 10 kHz. Phase 4: `pause` 2 s after `INIT`; write `continuous` false (a write that changes nothing keeps the pending measurement); `acquire`: that frame arrives; `acquire`: no frame; `single_sweep`; `acquire`: one frame |
| `AFshCloseDuringASweepReturnsWithin200Ms` | basic | standard write, `continuous` false, `sweep_time.auto` false, `sweep_time` 30 s, `single_sweep`; `acquire` on a thread; 2 s after `INIT`, `close`: returns within 200 ms; destroying the device within 200 ms |
| `AFshDeliversAtLeastTwoFramesPerSecondInContinuousMode` | basic | standard write (sweep time 0.02 s read back); a `DeviceRunner` with a `SteadyClock` watches for 10 s; a `write` of `rbw` 10 kHz during the run; ≥ 20 frames; every frame after the first one following the write has the write's settings sequence or later; no `unresponsive`, the settings sequence never goes down |
| `AFshRunsInARunnerForSixtySeconds` (`hw_long`) | basic | standard write, then a `DeviceRunner` (the frames of the first 15 s are continuous reads): ≥ 1 frame within 15 s; a `write` of `rbw` 10 kHz during acquisition delivers its values (the `rbw` write drops a frame held from a read it interrupted); at 15 s `continuous` false: no frame from a new measurement until 55 s — a frame held from a read in progress may arrive right after this write, because `continuous` is no `shapes_data` value; never `unresponsive`; the settings sequence never decreases |
| `AFshWritesAndReadsBackTheDisplayRange` | basic | write `display.range` 50: read back 50 (`applied`); restore the value read at the start and read it back |
| `AFshKeepsTheRbwAndAttenuationAcrossACloseAndOpen` | basic | write `rbw` 10 kHz and `attenuation` 15 dB through the plugin, read them back, close, open again and read them back as the instrument's (§2b): the open resets neither |
| `AFshKeepsTheRbwAndAttenuationAndTheOpenChangesNothing` | basic | the same write, close, open again with a recording: `rbw` and `attenuation` read back as written and the recording of the second open holds no state-changing command |
| `AFshKeepsTheRbwAndAttenuationAndTheOpenChangesNothing` | basic | the same write, close, then a recorded reopen (`?record` to a temp file): the values stay as the instrument holds them, and every write of the recording is free of the moved commands `INIT:CONT`, `FORM `, `FREQ:MODE`, `TRIG:SOUR ` and `SOUR:TG:POW` (§2b) |
| `AFshWritesAndReadsBackTheLevelUnit` | basic | open (the unit is read, none written); standard write; read the unit found; for each unit of the list (`DBM`, `DBUV`, `DBMV`, `V`, `W`, M10): write `unit.power`, expect `applied` and the read-back, and one continuous frame whose channel unit is the symbol and whose median converted back to dBm lies within 3 dB of the dBm frame's median; when the written unit differs from the one found: `schema_changed` and `changed` carrying the converted `ref_level` (M11); restore the unit found at the start and read it back |
| `AFshSelectsAndSwitchesATransducerFactor` | basic | open (the catalog and the transducer state are read, §2b); standard write; a **targeted read** of the six `correction.transducer` ids — the selection, state and unit found (§2c's targeted path, no new catalog); the primary factor to switch: `HE200A-500-3000.pritrd` when the catalog holds it (the bench's, 2026-12-11), else the first primary choice whose `.unit` reads `DBVM`, found by selecting the candidates one by one and reading `.unit` (M14: the catalog carries no unit); write `.select` → `applied`, the written file name read back, `schema_changed` false (the axis stands); one **combined write**, request order `{unit.power: DUVM, [1].state: true, [1].select: <the chosen>}` — the reverse of the §2c order — all `applied`, the commands sent `SEL` before `ON` before `UNIT:POW DUVM` (DUVM is accepted only because the factor is on first), `schema_changed` true, `changed` carrying a `ref_level` in `dBµV/m` — the factor's shift, logged as M14 (−30 dBm reads 107.5 dBµV/m with `HE200A-500-3000`) — and `unit.power`; read `unit.power` `DUVM`; one continuous frame whose channel unit is `dBµV/m` and whose provenance carries the six transducer ids; write `[1].state` false: the axis and the five choices come back; the secondary `FSH-Z38` (a catalog choice): select, on, off — `applied`, the axis untouched; **restore**: the selection found — re-selected when it is one of the catalog's ids, and left selected-but-off, said aloud, when it is none (nothing selected or a label the catalog does not name: there is no documented deselect) — the state, the `unit.power` of the axis and the `ref_level` found at the start, and reads them back |
| `AFshCoercesAWindowWithStartAboveStop` | basic | write `sweep.start` above `sweep.stop`: the entries `coerced`, the FSH holds the window [start, start + 10 Hz]; write `sweep.stop` below `sweep.start`: `coerced`, it holds [stop − 10 Hz, stop]; restore the window |
| `AFshContinuousStatusPollSeesADisplayChange` | basic | `status_interval` 300 ms: write `unit.power` `DBM` through the plugin first (the test writes the unit its conversion assertions need), a continuous watch: after the first poll a second raw connection writes `DISP:TRAC:Y:RLEV -40`, `DISP:TRAC:Y 80` and `UNIT:POW DBUV`; the next poll reports all three with `changed` (the reference level converted to 66.99 dBµV, M11), the sequence raised by one; restore the unit first, then both values |
| `AFshSwitchesTheGpsReceiverAndReadsBackItsState` | basic | open (the state line and, when connected, the position line are read, §2b step 7); read the seven GPS ids as found; write `gps.receiver` to the opposite of the found state: `applied`, the read-back holds it and `changed` carries it (TearDown writes the found state back, also when an assert fails); write the found state back and read it back; read the position ids again and check the report is consistent — `position.fix` `none` with the coordinates and the satellites without a value, or a fix with all three coordinates and the satellite count; with no GPS receiver connected on the bench the former (M15), logged |
| `AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference` | basic | open; read the four ids as found and log them (M18); write all four in one combined write in the reverse of the §2c order, each to a value that differs from the one found — the source to `external` when it is `free_run`, else `free_run`; the slope to its opposite; the impedance to 75 when it is 50, else 50; the reference to its opposite — every entry `applied` with the read-back and `changed` carrying its value; write the found values back in one write and read them back; the fixture's `restore_lines` hold the found four |
| `AFshWritesTheImpedanceAndTheLevelsFollow` | basic | standard write; write `input_impedance` 50 through the plugin first; one continuous frame (median m50); write 75: one frame whose median differs from m50 by more than 1 dB — the shift logged as M17 — and whose provenance carries `input_impedance` 75; write the impedance found at the start back and read it back; `restore_lines` hold it |
| `AFshWaitsForAnExternalTriggerAndIsCancelled` | basic | open; read the four as found; `restore_lines` hold them; write `trigger.source` `external` (`applied`); a continuous watch on a thread, `close` 2 s after its start: `cancelled` within 200 ms, no frame, the reports say "waiting for trigger"; write `continuous` false, arm `single_sweep`, a second watch on a thread, `close` 2 s after its `INIT`: `cancelled` within 200 ms, no frame, the writes after the `INIT` are the `*ESR?` polls alone — no trace query (M16); a targeted read of the four answers with the source still `external` (the connection works); write the found source back — the waiting measurement drops with its `ABOR` — and read it back |
| `AFshWritesAndReadsBackTheMinorSettings` | basic | open; read the five minor settings as found and log them (M19–M23); `restore_lines` hold them; the standard write; each setting written alone to a value that differs from the found one — `freq.offset` 1000 Hz, `sweep.center_step` 250000, `display.ref_position` 5, `display.scale` `linear`, `trigger.level` 30: `applied` with the read-back and `changed` carrying it (the window replies carry the offset while it is set — logged, M20); one combined write in the reverse of the §2c order applies all five; the out-of-range writes are logged as `rejected` with the queue messages (`freq.offset` 200 GHz, `trigger.level` 150, `sweep.center_step` 0.5, `display.ref_position` 11 — M19–M23); the sequence rises by one for the `freq.offset` and `trigger.level` writes and stands for the other three (logged); the found values go back and read back. |
| `AFshReadsTheDeviceMarkerResults` | basic | the standard write; `run("frequency_counter", {frequency: 433.92 MHz})`: `Ok` and the result holds `frequency` — the count or no value, logged (over the floor the count is no meaningful frequency, M25); `run("noise_marker", {frequency})`: `Ok` and the result holds `noise` — the density, logged (M26); `run("ndb_down", {frequency, db: 6})`: `Ok` and the result holds `left_frequency`, `right_frequency` and `bandwidth` — no value over the floor, logged (M27); after every action a raw connection reads the save line back as it was found before it (M24); under `sweep.span` 0, `run("noise_marker", ...)` is `Error{Code::invalid_argument}` naming the frequency window and the span goes back (the recording holds the write). |
| `AFshSwitchesToTheNetworkAnalyzerAndBack` | basic | open (`SAN`); write `mode` `network_analyzer`: `applied`, `schema_changed`, the switch logged within `mode_switch_limit` (M31); one `read({})` in `NAN` holds every readable id and no spectrum id; write `mode` `analyzer` back and read it; the teardown reopens (the open switches to `SAN`, the generator off) |
| `AFshWritesAndReadsBackTheNetworkAnalyzerSettings` | basic | open; `mode` `network_analyzer`; read the settings as found and log them; `restore_lines` hold the window, the select and the level found; the standard NAN write: every entry `applied` or `coerced` with the read-back; `sweep.start` 50 kHz `rejected` with the queue message (M36); `generator.level` −23.5 `coerced` to −24 (M33); `s_parameters.select` `reflection`: the schema's channels follow (a schema change) and read back `S22`; the found values go back and read back; `mode` `analyzer` |
| `AFshDeliversANetworkAnalyzerFrame` | basic | open (`status_interval` 300 ms); `mode` `network_analyzer`; the standard NAN write; `continuous` false, `single_sweep`: one frame of the stream `s_parameters`, the channel `s12`, 631 finite complex values, `x` the window in Hz, the provenance carries the `shapes_data` ids, `uncalibrated` as the flags hold (logged); `s_parameters.select` `reflection`: one frame, the channel `s22`; `continuous` true: a watch until one frame — the 13-value status poll, due at once after the open (M40), the frame read while the sweep runs — then idle; `mode` `analyzer` |
| `AFshMeasuresTheThruOfTheTrackingGenerator` | `hardware_rf`, `fsh_input_10db` | open; `mode` `network_analyzer`; window 950 MHz–1.05 GHz, `if_bandwidth` 10 kHz, `s_parameters.select` `transmission`, `generator.level` −20 (bench rule 3); one measurement: the 631 magnitudes of `s12` — the median within −10 ± 1.5 dB (the thru's attenuation; probe 2026-12-15: −9.92, M37) and max − min < 1.5 dB (flat, M37); the phases logged; `mode` `analyzer`, the level and window found go back; the teardown reopens (`SAN`, the generator off) |

The advanced-tier comparison of the layer-2 noise marker against the FSH's own lives in the server's layer-2
hardware test (`server/tests/hw_measure.cpp`, the suite `HwMeasureFsh`, setup `fsh_input_10db`):
`AFshNoiseMarkerAgreesWithTheLayerTwoNoiseMarker` opens the FSH at `RFBENCH_FSH_HOST` through the manager, makes the
standard write, watches, sets a `noise` marker at 433.92 MHz with `measure.set`, and takes 16 pairs per detector
(`sample` then `rms`, each written through the plugin): the `noise_marker` action's result against the newest
processed frame's layer-2 density (the probe took 8 pairs per detector; the test takes twice as many). It logs the
mean and the spread of the difference and asserts each mean within
the tolerance the measured spreads give — ±3.0 dB with the sample detector and ±1.5 dB with the RMS:
the layer-2 readout is one pixel (σ ≈ 4.2 dB sample, 1.6 dB RMS over the floor, the 2026-12-14 probe), the FSH's a
nine-pixel average, and the probe's measured differences (8 pairs per detector) carried the standard errors 1.49 dB
and 0.55 dB — the single-pixel spread over √8, so the difference is dominated by the layer-2 readout; the test takes
twice as many pairs, so ±3.0 and ±1.5 dB are about 3–4 standard errors of the means it expects, and at least 2–2.7
the probe's own standard errors; [measurement.md](../measurement.md)'s Noise marker holds the numbers and
the reading. The counter comparison against a signal is not runnable on this bench — the tracking generator is
undefined in `SAN` (M28, §3) — so `AFshReadsTheDeviceMarkerResults` checks the counter's protocol and its no-value
answers, and measurement.md's Frequency counter says so. The test switches no output on (the FSH has none in `SAN`);
its fixture closes the device at its end, also on failure. The test has not run on the bench; the numbers it would log are the probe's until it runs.
