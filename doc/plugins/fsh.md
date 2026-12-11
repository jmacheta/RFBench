# Plugin `fsh`: Rohde & Schwarz FSH4, FSH8, FSH13 and FSH20

Step P7a implements the spectrum analyzer mode and the device settings; step P7b the tracking generator, the network analyzer mode, markers and native measurements. Facts
marked "v1" come from `attic/v1/plugins/fsh/fsh_plugin.cpp` and `attic/v1/tests/data/fsh_*.jsonl`, a source of facts only. Facts marked M1–M9 are measured by the P7a
hardware tests and written into the place §5 names before the code relies on them.

## 1. Identity and connection

- SCPI over a raw TCP socket, port 5555, lines ending `\n`. Over USB the FSH is a network device (RNDIS) at `172.16.10.10` (v1), so one TCP transport covers both.
- Address: `fsh:<host>[:<port>][?record=<file>]`, e.g. `fsh:192.168.11.117`. `parse_address` (device model §1) gives the locator `<host>[:<port>]`. `<host>` is a
  non-empty name or IPv4 address without `:`; `<port>` is decimal 1–65535, default 5555. An empty host, a second `:`, an empty, non-numeric or out-of-range port, or an
  option other than `record` is `Error{Code::invalid_argument}` naming the part. Pure function: `Result<FshLocator> parse_fsh_locator(std::string_view)`,
  `struct FshLocator { std::string host; std::uint16_t port; }`. `record=<file>` wraps the stream with `transport::record`.
- `*IDN?` answers `Rohde&Schwarz,FSH20,120655/030,V3.50` (bench unit, `fsh_spectrum.jsonl` line 3): vendor, model, serial, firmware. Pure function
  `bool is_fsh_idn(std::string_view)`: exactly 4 comma-separated parts, the first `Rohde&Schwarz`, the second `FSH4`, `FSH8`, `FSH13` or `FSH20` (v1 `models`).
- `*OPT?` answers `K40,K42,K43,K15,K16` on the bench unit; reported unchanged as `options`; P7a decides nothing by it.
- Bench unit: FSH20, serial `120655/030`, firmware `V3.50`, at `192.168.11.117` (LAN, VPN) and `172.16.10.10` (USB) ([bench rules](../development/hardware_bench.md)).
- Connecting: `TcpSocket::connect(host, port, 3 s)` (v1 `connect_time`); one connection per open device. The FSH accepts a second connection while one is open and answers `*IDN?` on it; the first connection keeps working (M5, measured); no part of the
  plugin connects to an address that has an open device.

### Discovery

`discover` lists configured addresses and FSHs on USB (device model §10). A LAN FSH is found only through a configured address.

1. Each `context.configured` entry of plugin `fsh` whose locator parses, in order. Entries with the same host (case-insensitive) and port (default applied) are one; the
   first spelling is listed. An entry in `context.open` is listed `Found{address, "R&S FSH", "", true}` without connecting. Any other: connect (timeout
   `min(3 s, time left until context.deadline)`), send `*IDN?`, read for at most `min(2 s, time left)`, close; nothing else is sent. An FSH reply lists
   `Found{address, "R&S <model>", <serial>, false}`; a refusal, timeout or other reply lists nothing and logs nothing.
2. Each `context.usb` entry with vendor 0x0aad and product `FSH4`, `FSH8`, `FSH13` or `FSH20` (v1 `fsh_plugin.cpp:1526–1540`) is listed
   `Found{"fsh:172.16.10.10", "R&S <product> on USB", "", in_use}` without connecting, unless step 1 listed host `172.16.10.10` port 5555; `in_use` when the address is in
   `context.open`.
3. After `context.deadline` the remaining entries are not tried. No port is probed, no address guessed.

## 2. Command protocol

- `transport::Scpi` with `ScpiDialect{"\n", "SYST:ERR?", ScpiErrors::queue, 5 s}`. `Scpi::command` writes a command, then reads the error queue until `0,"No error"`; a
  queue entry is `<code>,"<text>"`, e.g. `-222,"Data out of range;Span[0] out of range."` (`fsh_device_error.jsonl`, hand-written). `Scpi::query` and `Scpi::command`
  discard unread input before they write.
- `Scpi`'s `is_aborted` is `current && current->stop_requested() != StopReason::none` (device model §4.1). In `open`, `read` and `write` an abort returns
  `Error{Code::cancelled}`; there only `close` occurs (device model §8). An aborted read leaves a written command written.
- Latency (`fsh_spectrum.jsonl`): `*ESR?` answers in 18–88 ms during a sweep, the first after `INIT` in 251 ms (lines 71–72); a checked command takes 0.03–0.7 s
  (lines 53–55, 26–28). During a sweep of 10 s (M4, 669 polls): median 28 ms, 95th percentile 256 ms, maximum 815 ms, the first after `INIT` 364–495 ms; a settings query
  takes about 0.6 s and `INST?` 15–110 ms.
- P7a sends only the commands below; `NoFshRecordingContainsAnUnlistedCommand` checks every recording.

| Command | Reply, meaning |
| --- | --- |
| `*IDN?`, `*OPT?` | §1 |
| `*CLS` | no reply; clears the event status, the questionable registers (v1 `fsh_plugin.cpp:1137`) and the error queue (`:735`) |
| `INST?` | `SAN` spectrum analyzer, `NAN` network analyzer, other names (P7b) |
| `INST SAN` | switches to the spectrum analyzer; silent for 12–16 s (§2b) |
| `SOUR:TG:POW -40` | the network analyzer's generator level; sent only by the mode switch (§2b) |
| `INIT:CONT OFF`, `FORM ASC`, `UNIT:POW DBM`, `FREQ:MODE SWE`, `TRIG:SOUR IMM` | open sequence (§2b) |
| the settings query (below) | 21 values separated by `;` |
| `FREQ:SPAN <n>`, `FREQ:CENT <n>` | Hz, 3 decimals: `FREQ:SPAN 2000000.000` |
| `BAND <n>`, `BAND:VID <n>` | Hz, 0 decimals: `BAND 30000` |
| `BAND:AUTO <b>`, `BAND:VID:AUTO <b>`, `INP:ATT:AUTO <b>`, `SWE:TIME:AUTO <b>`, `INP:GAIN:STAT <b>` | `<b>` is `ON` or `OFF` |
| `DISP:TRAC:MODE <m>`, `DET <d>` | `<m>`: `WRIT`, `MAXH`, `MINH`, `AVER`; `<d>`: `APE`, `POS`, `NEG`, `SAMP`, `RMS` |
| `DISP:TRAC:Y:RLEV <n>`, `DISP:TRAC:Y:RLEV:OFFS <n>`, `INP:ATT <n>`, `SWE:TIME <n>`; `SWE:COUN <n>` | `%g`; integer (v1 `fsh_plugin.cpp:1083–1104`) |
| `DISP:TRAC:Y <n>` | the display range in dB, `%g`; the FSH rounds it to whole dB and refuses a value outside 1–150 (`-222,"Data out of range;FsmScaleRangeManual[0] out of ..."`, bench 2026-12-11: 50.5 reads back 51) |
| `*CLS;:INIT;*OPC` | starts one measurement; no reply, not checked; `*ESR?` bit 0 is set at its end |
| `INIT:CONT ON` | the FSH sweeps by itself; sent by `acquire` at the start of a continuous watch and turned off at idle and close (§2d) |
| `*ESR?` | integer: bit 0 operation complete; `0x3C` query, device, execution or command error |
| `STAT:QUES?;:STAT:QUES:POW?` | two integers, e.g. `0;0` |
| `STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?` | four values in one line, e.g. `0;0;-30;100.000000`: the two flags, the reference level in dBm and the display range in dB; sent by the continuous status poll (§2d) |
| `TRAC:DATA? TRACE1` | 631 comma-separated levels, dBm in `FORM ASC` (the single measurement); an IEEE block `#4` + 4 digits + 631 float32 little endian + `\n` in `FORM REAL,32` (the continuous watch, §2d) |
| `FORM REAL,32` | the trace format the continuous watch holds across its frames (§2d): written once when the watch starts reading traces and the instrument is not already in it; `FORM ASC` is written when the watch ends (idle, close) or a read is abandoned |
| `ABOR` | ends the running measurement |
| `SYST:POW:SOUR?`; `SYST:POW:STAT?` | `ADAP` or `BATT`; charge in percent, `99.1e+36` when none |
| `SYST:ERR?` | the error query of `Scpi::command` |

The settings query, fields numbered 1–21:

```
FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:Y?
```

Fields: 1 center Hz, 2 span Hz, 3 RBW Hz, 4 RBW auto, 5 VBW Hz, 6 VBW auto, 7 detector, 8 trace mode, 9 sweep count, 10 reference level dBm, 11 offset dB,
12 attenuation dB, 13 attenuation auto, 14 preamp, 15 sweep time s, 16 sweep time auto, 17 trigger source (`IMM`, `EXT`), 18 slope (`POS`, `NEG`), 19 impedance Ω,
20 reference (`INT`, `EXT`), 21 display range dB. Example (factory state; fields 1–20 as in `fsh_spectrum.jsonl` line 22, field 21 as measured on the bench 2026-12-11):
`1000000000.000000;10000000.000000;100000.000000;0;1000.000000;0;RMS;WRIT;1;-40;0.000000;10.000000;0;0;0.250000;1;IMM;NEG;50.000000;INT;100.000000`. Numbers are plain decimals,
booleans `0` or `1`. Pure function `parse_fsh_settings` (`Result<FshSettings>`): another field count, a non-number in fields 1–6 and 9–16 or 19 or 21, or a name outside the lists (fields 7, 8, 17,
18, 20) is `Error{Code::device_error}` naming the reply (v1 `State::read`). Fields 17–20 have no parameter in P7a.

**Never send:** `*RST`, `SYST:PRES` (reset the setup); any `INST` but `INST SAN` (the network analyzer runs the generator); `SYST:COMM:*` (changes the
network address), `MMEM` commands that store, load, copy or delete files (`MMEM:STOR`, `MMEM:LOAD`, `MMEM:COPY`, `MMEM:DEL`, …; queries such as `MMEM:CAT?` are allowed, hardware_bench.md rule 8); any generator command but `SOUR:TG:POW -40`. This is policy; the sources do not list them. `INIT:CONT ON` was on this
list until P5e: the continuous watch (§2d) sends it and turns it off at idle and close, so the instrument is left as the next open found it.

## 2a. Models

Highest frequency: FSH4 3.6 GHz, FSH8 8 GHz, FSH13 13.6 GHz, FSH20 20 GHz; lowest center 9 kHz; 631 points per trace for every model (v1 `fsh_plugin.cpp:53`, `:85`,
`:933`). The plugin enforces none of these; the device refuses or clamps.

## 2b. Open and close

`Driver::open` parses the address, connects, wraps with `record` when asked and calls `Result<std::unique_ptr<device::Device>> open_fsh(std::unique_ptr<transport::Stream>
stream, device::Host &host, device::Progress &progress, FshOptions options = {})`, with `struct FshOptions { std::chrono::milliseconds status_interval{10000},
sweep_limit_floor{60000}, mode_switch_limit{18000}; }`. Every wait of open checks `progress.stop_requested()` at least every 50 ms and returns `Error{Code::cancelled}`.

Sequence (each a checked `Scpi::command` unless noted; a queue error fails open with `Error{Code::device_error}` carrying the `Scpi` message):

1. `*IDN?` (`Scpi::query`). Not an FSH: `Error{Code::unsupported}`, message `this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '<reply>' to *IDN?`; nothing more is sent.
2. `*OPT?` (query); `*CLS` (`Scpi::write`, not checked).
3. `INST?` (query). Any reply but `SAN` runs the mode switch below.
4. `INIT:CONT OFF`, `FORM ASC`, `UNIT:POW DBM`, `FREQ:MODE SWE`, `TRIG:SOUR IMM` (a sweep waiting for a trigger never ends).
5. The settings query; `SYST:POW:SOUR?`; `SYST:POW:STAT?` (queries).

After open: `Schema::device_label` is `R&S <model> (<firmware>)`, e.g. `R&S FSH20 (V3.50)`; `continuous` true; nothing pending; settings sequence 1. Other settings stay as
the FSH kept them between sessions (`fsh_settings.jsonl` line 22 opens at 433.92 MHz, span 2 MHz, RBW 30 kHz auto; `fsh_spectrum.jsonl` line 22 at the factory state).

**Mode switch** (v1 `fsh_plugin.cpp:887–925`, `:715–745`; also run by a write of `mode` = `analyzer`):

1. When `INST?` answered anything but `SAN` (as v1): `SOUR:TG:POW -40`, checked, a refusal ignored (the generator runs at its kept level until the switch; −40 dBm is v1's lowest).
2. `progress.busy_until(now + mode_switch_limit, "switching to the spectrum analyzer")`.
3. Write `INST SAN`. Loop: write `INST?`, `Scpi::read_reply(min(1 s, time left))`. `SAN` ends the loop; another reply waits `min(300 ms, time left)` and repeats; a
   timeout repeats at once. The FSH answers the old mode for under 0.5 s, then nothing until `SAN`: 15.4 s after `INST SAN` in `fsh_open_in_network_mode.jsonl`
   (lines 12–18), 12.2 s in `fsh_vna.jsonl` (lines 259–267). Both recordings omit the unanswered polls.
4. After `SAN`: wait 300 ms (a late `INST?` reply, v1 `late_reply_time`), `*CLS` checked (clears the errors the unanswered polls left), `progress.not_busy()`.
5. No `SAN` within `mode_switch_limit`: `progress.not_busy()`, `Error{Code::timeout}`, message `the FSH did not enter the mode SAN in time`. An abort:
   `progress.not_busy()`, `Error{Code::cancelled}`.

The `Device` destructor writes `ABOR` (`Scpi::write`) when a measurement is pending (also `lost`), `FORM ASC` when the instrument is
in `FORM REAL,32` (§2d), and `INIT:CONT OFF` when the FSH sweeps continuously (§2d), else nothing; it reads nothing and ignores a
failed write.

## 2c. Read, write, run

- `read(ids)` queries the device: the settings query for the spectrum values, `INST?` for `mode`, the two power queries. `continuous`, `options` and `sweep.points` come
  from the plugin's copy. In single measurement a pending measurement stays pending; in continuous mode `read` first finishes a pending trace read and keeps its
  frame in `held` (§2d). `INST?` other than `SAN` is `Error{Code::device_error}` with the message of §2d's mode check.
- Every `Device` method first reads an awaited reply (§2d) and keeps it for `acquire`: reading `*ESR?` clears the register, so a dropped reply loses the end.
- `write` applies the entries in the order below; results are in request order. An entry is `rejected` with a message naming the id and the reason when its id is
  unknown or read-only, its value has the wrong type, is not finite or is outside its choices, or it is `sweep.points` other than 631 (`the FSH sweeps 631 points`). A
  refused command makes its entries `rejected` with the `Scpi::command` message (`'<command>': the instrument reports <entry>`). The write continues with the other
  entries and returns `Error` only for a transport failure.
- Order (v1 `fsh_plugin.cpp:1069–1124`, mode first): (1) `mode`; (2) the window; (3) `rbw.auto`, `rbw`; (4) `vbw.auto`, `vbw`; (5) `trace[1].mode`,
  `trace[1].average_count`, then `detector` (the trace mode couples the detector); (6) `attenuation.auto` = true; (7) `ref_level.offset`, `ref_level` (with automatic
  attenuation the level sets the attenuation), `display.range`; (8) `attenuation.auto` = false, `attenuation`; (9) `preamp`; (10) `sweep_time.auto`, `sweep_time`; (11) `continuous`:
  copy; `false` sends `INIT:CONT OFF` when the FSH sweeps continuously (unchecked, no read-back) and clears the `sweeping` state, `true` sends nothing — `acquire`
  starts the sweep (§2d). A write
  that sent settings commands while the FSH sweeps continuously stamps the time (a mode switch stamps too): the first frame after it waits one sweep time plus 100 ms (§2d).
- **Pairs.** In each pair the auto entry's command precedes the value's: `…:AUTO OFF` then the value. A lone value sends only the value command; the FSH then switches
  the value's auto switch off (M1, measured for RBW, VBW, attenuation and sweep time). `BAND:AUTO OFF`, `BAND:VID:AUTO OFF`, `INP:ATT:AUTO OFF` and `SWE:TIME:AUTO OFF` are accepted.
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on (center, span) of the last settings query: `start` keeps the stop, `stop`
  keeps the start, `center` keeps the span, `span` keeps the center. A `sweep.start` or `sweep.stop` entry that would leave the span negative is `coerced`, not rejected:
  the written edge wins and the other edge moves toward it as closely as the smallest span the FSH accepts allows — 10 Hz (bench, 2026-12-11: `FREQ:STAR 444920000`
  with stop 434920000 reads back STAR 444920000, STOP 444920010, SPAN 10; `FREQ:STOP 434920000` with start 444920000
  reads back STAR 434919990, STOP 434920000) — and the entries of a coerced window write are `coerced` with the window
  the FSH holds, whatever the read-back equality of the read-back bullet below would say. A `sweep.span`
  entry with a negative span rejects every window entry (`the window must end above its start`) and sends no window
  command. Otherwise `FREQ:SPAN` then `FREQ:CENT` are sent (v1 order). `FREQ:SPAN` belongs to `sweep.span`, `FREQ:CENT` to `sweep.center`, both to
  `sweep.start` and `sweep.stop`; an entry is `rejected` when a command it belongs to is refused. Span 0 is zero span.
- **Mode.** `mode` = `analyzer`: `INST?`; `SAN` is `applied` with no command, anything else runs the mode switch (§2b). Other values are `rejected` with
  `only the analyzer mode can be entered (P7a)` and send nothing.
- **Pending measurement.** A write with an entry of a `shapes_data` parameter first sends `ABOR`, then `*CLS`, both checked; the measurement is dropped (device model
  §4.2). `continuous` alone does not abort. In continuous mode there is no pending measurement: the write sends neither `ABOR` nor
  `*CLS` (the FSH restarts its own sweep with the new settings), and a frame held from a trace read in progress is dropped when the write changes a `shapes_data` value (§2d).
- **Read-back.** A write that sent a settings command (the unchecked `INIT:CONT` commands, `INST?` and an all-rejected write are none) ends with one settings query. An entry whose read-back differs from the request is `coerced` with the
  read-back; numbers are equal when `|a − b| ≤ 1e-6 + 1e-9·|a|`. `changed` has every value that differs from the copy before the write. The settings sequence rises by
  one when the write sent a command for a `shapes_data` parameter or a `shapes_data` value changed; `schema_changed` is false (one static range per row; the attenuation range does not depend on the preamp, M2).
- Off-step values (RBW 4 kHz, attenuation 7 dB) are sent as given (device model §4.2); the FSH rounds them (v1 `fsh_plugin.cpp:1013`; M2: RBW 4 kHz reads back 3 kHz, attenuation 7 dB reads back 5 dB, both `coerced`). A value out of the FSH's range is refused with
  a queue entry: span 30 GHz gives `-222,"Data out of range;Span[0] out of range."` (not clamped; the entry is `rejected`, `FREQ:CENT` is still applied), a manual sweep time of 0.01 s
  or less gives `-222,"Data out of range;SweepTime[0] out of range."` (M2, M3). With the preamp on, 40 dB attenuation is accepted.
- A settings query during a sweep leaves it running (read of all values 0.7 s into a sweep of 10 s, M7); a write that aborts it takes 1.3 s.
- `run("single_sweep")` sets `armed` and returns; any other action is `Error{Code::invalid_argument}`.

## 2d. acquire

`acquire` works in two modes. With `continuous` true the FSH sweeps by itself (`INIT:CONT ON`) and every pass reads its newest trace (Continuous mode below). With
`continuous` false one measurement at a time is started with `*CLS;:INIT;*OPC` and its end polled with `*ESR?` (Single measurement below); `single_sweep` arms the
single measurement — in continuous mode the armed flag changes nothing. With nothing pending and neither `continuous` nor `armed` a call checks the mode and
returns `Ok` without measuring. Both modes check the mode once per call when nothing is pending and poll the status when
`status_interval` has passed since `last_status` (set at the end of open); every wait checks `stop_requested()` at least every 50 ms.

**Mode check** (both modes): `INST?`, once per call. In single measurement it runs at the start of the call when nothing is pending; in continuous mode it runs at
the start of the call or — when the call begins with a pending `trace` read — at the start of the next pass, after the delivered frame and before that pass's
status poll or query; a pass that ends on a stop reason does not run it. Not `SAN`:
`sink.changed({mode})` (no `schema_changed`:
the schema is mode-independent), then `Error{Code::device_error}`, message `the FSH is in the mode <reply>; write mode analyzer to return`.

### Continuous mode

State: `sweeping` (the `INIT:CONT ON` of this watch is in effect), `real32` (the instrument is in `FORM REAL,32`; the watch holds the format across its frames),
`stamp` (when the last stamping command went: the `INIT:CONT ON`, or a write that sent settings,
§2c), `trace` (a `TRAC:DATA? TRACE1` query written whose reply is not yet complete: the bytes read so far, and the window, sequence and provenance the
frame carries), `held` (a frame finished from a pending `trace` read by `read`, `write` or `run`; the next `acquire`, in either mode, delivers it before its own
work), `last_flags` (the flags of the last status poll; false before the first). No query is written while one is awaited.

`acquire(sink)` sets `current`, takes a pending trace read first, then loops. It checks `stop_requested()` at the top of every pass, after every slice and every
sleep (at most 50 ms apart), as the single measurement does.

1. **Status.** When due: `STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?` (`Scpi::query`, one round trip),
   read into `last_flags` and into the copies of `ref_level` and `display.range` — pure function `Result<FshPoll> parse_fsh_poll(std::string_view)`:
   another field count or a non-number in one of the four is `Error{Code::device_error}` naming the reply. Values that
   differ from the copy go to `sink.changed(values, sequence)`, the sequence raised first when one is `shapes_data`, so a
   change made on the front panel reaches the plot; the frames delivered until the next poll carry the flags — a frame's flags
   are `last_flags` at its delivery, not a snapshot at its query. The other settings and
   power queries are not repeated while watching: the plugin's copy is current after open and every write, and a change made on the front panel is seen by `read`
   (the read at the start of a watch, a refresh).
2. **Start.** When not `sweeping`: write `INIT:CONT ON` (unchecked), set `sweeping` and `stamp`.
3. **Wait.** Until one sweep time + 100 ms has passed since `stamp`, so the frame belongs to the settings of the last write (the FSH restarts its sweep itself after
   a write, §2c): sleep in slices of at most 50 ms, checking `stop_requested()` between them, and report progress every 200 ms, `min(0.99, elapsed / (sweep time +
   100 ms))`, "sweep".
4. **Read.** When the instrument is not in `FORM REAL,32`, write it (unchecked) — the watch holds the format across its frames, one `FORM` per watch, not per frame
   (P5k, bench 2026-12-11: the FSH answers `FORM REAL,32;TRAC:DATA? TRACE1` in a median 98 ms and a bare `TRAC:DATA? TRACE1` in a median 55 ms, the whole reply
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

Stop: `close` returns `Error{Code::cancelled}` at once. `idle` returns `Ok` at once, writing `FORM ASC` when the instrument is in `FORM REAL,32` and `INIT:CONT OFF`
when `sweeping`, clearing both (unchecked; a failed write is ignored, as the destructor's): the watch is over, and the instrument is left as the next open found it —
§2b's open sequence turns continuous off and sets `FORM ASC`, and
the next `acquire` writes `INIT:CONT ON` again and stamps, so its first frame waits one sweep time + 100 ms as after a write. The destructor writes `FORM ASC` when
the instrument is in `FORM REAL,32` and `INIT:CONT OFF` when `sweeping` (the close path). A command-pause leaves the sweep running: the queued write's settings restart it and stamp (§2c), and the resumed `acquire`
continues without a new `INIT:CONT ON`.
A trace query that timed out does not stay (step 4); a trace query whose reply was only partly read stays pending: the next `acquire` finishes the block and
delivers its frame; `read`, `write` and `run` finish the block first — their queries would otherwise overtake it on the stream — and keep the finished frame in
`held` for the next `acquire`; a write that changes a `shapes_data` value drops `held` (§2c).

### Single measurement

State: `pending` (start times, settings sequence, window and provenance at the start, estimate `T`; stage `polling` or `lost`), `awaiting` (one query written, its reply
unread: `*ESR?`, `STAT:QUES?;:STAT:QUES:POW?` or `TRAC:DATA? TRACE1`, plus a kept reply), `armed`. These queries are written with
`Scpi::write`; their replies are read with `Scpi::read_reply` slices of at most 50 ms. No query is written while one is awaited. A reply unread 5 s after its query:
`Error{Code::timeout}`, the reply is abandoned; the measurement is `lost` when that reply was `*ESR?`'s, else (`STAT:QUES?` or `TRAC:DATA?`, whose `*ESR?` bit 0 was already read
and cleared) the measurement ends: `pending` is cleared and the next call starts a new one.

`acquire(sink)` sets `current`, takes a kept or awaited reply first, then loops. It checks `stop_requested()` at the top of every pass, after every slice and every
sleep (at most 50 ms apart):

1. **Status.** Nothing pending and `status_interval` passed since `last_status`: the mode check (not repeated in this call), then the settings query, `SYST:POW:SOUR?`,
   `SYST:POW:STAT?`; values that differ from the copy go to `sink.changed(values, sequence)`, the sequence raised first when one is `shapes_data`.
2. **Start.** Nothing pending and `armed`: write `*CLS;:INIT;*OPC`; record `time_start` (system clock) and the steady start; clear `armed`; copy window,
   sequence and provenance. `T = average_count × (sweep_time + 0.3 s)` from the copy (v1: 4 sweeps of 0.02 s took 1.25 s, `fsh_spectrum.jsonl` lines 70–114). Measured durations from `INIT` to the trace (M6): count 1 at 0.02 s
   1.24 s; count 4 at 0.02 s 1.84 s; zero span at 0.1 s 0.72 s; count 1 at 10 s 10.75 s. `T` underestimates short measurements by about 1 s; it only scales the progress and the limit (step 5).
   Not armed: return `Ok`.
3. **Poll.** Write `*ESR?`. A reply with `bits & 0x3C`: `Scpi::check_errors`, drop the measurement, `Error{Code::device_error}` naming the status. Bit 0: step 6. Else
   sleep 20 ms (v1 `poll_interval`) and poll again.
4. **Progress.** `progress.report(min(0.99, elapsed / T), "sweep")` at the start and every 200 ms. The FSH answers during a sweep, so `acquire` never calls `busy_until`
   (device model §4.5).
5. **Limit.** Older than `max(sweep_limit_floor, 2 × T)`: the measurement is `lost`, `Error{Code::timeout}`, no `ABOR` (device model §4.5). The next call polls `*ESR?`
   with `Scpi::query` (it discards a late reply) until bit 0, reporting as step 4, reads no trace and starts a new measurement.
6. **Complete.** `STAT:QUES?;:STAT:QUES:POW?` (flags), then `TRAC:DATA? TRACE1`: 631 numbers, else `Error{Code::device_error}` naming the reply.
7. **Deliver.** `sink.frame(...)`, clear `pending`; the next pass starts the next measurement or stops.

Stop reasons: `close` returns `Error{Code::cancelled}` at once; `pause` and `idle` return `Ok` at once, leaving the measurement pending and its reply awaited; the next
call continues without a second `INIT`.

**Flags** (v1 `fsh_plugin.cpp:54–56`; pure function `Result<FshFlags> fsh_flags(std::string_view)`; the trace and the charge have `parse_fsh_trace` and `parse_fsh_charge`): `uncalibrated` when the first number has bit 10 (UNCAL) or bit 4 (temperature)
set; `overload` when the second has bit 2 (IF overload). In continuous mode the flags come from the status poll (step 1), false before the first.

**Frame** (stream `spectrum`, channel `trace[1]`): `x` is `Grid{center − span/2, center + span/2, 631}` in `Hz` from the window at the start (zero span:
`Grid{0, sweep_time, 631}` in `s`, M3); 631 `float` in `dBm`; `time_start` at the `INIT` write, `time` when bit 0 was seen; the sequence at the start; no
`device_sweep_count`; `provenance` every `shapes_data` parameter as read back before the start; `complete` true, `gap` false, `info` empty. In continuous mode
`time_start` and `time` are both the read time and `x`, the sequence and the provenance follow §2d step 5. In `max_hold`, `min_hold`
and `average` one `INIT` runs `average_count` sweeps and gives one frame (v1).

## 2e. Commands per frame and per write (P5e audit, P5k continuous update)

Measured on the bench through `rfb serve --log-level trace` (P5d, P5k); FSH20 V3.50 over the VPN (~40 ms per query idle, ~50 ms while sweeping), standard write, sweep time 0.02 s.

| | Before (P5d) | After (P5e, P5k) |
| --- | --- | --- |
| Per frame, continuous | `*CLS;:INIT;*OPC` + 4–5 × `*ESR?` + `STAT:QUES?;:STAT:QUES:POW?` + `TRAC:DATA? TRACE1` in ASCII: 7–8 writes, 6–7 round trips, ~1.05 s per frame | P5e: `FORM REAL,32;TRAC:DATA? TRACE1` + `FORM ASC`: 2 writes, 1 round trip (~0.09 s read) per frame, 7.8–10.9 frames/s. P5k: `TRAC:DATA? TRACE1` with the watch holding `FORM REAL,32`: 1 write, 1 round trip (median 53–67 ms on the bench) per frame, `FORM REAL,32` once per watch; measured 13.0–16.8 frames/s on the owner's unit and 17.9–18.9 on the bench unit |
| Per frame, single measurement | as before | unchanged |
| Per status poll | settings query + `SYST:POW:SOUR?` + `SYST:POW:STAT?`: 3 round trips (~0.4 s) every `status_interval` (the `INST?` mode check runs once per call in both columns) | continuous: `STAT:QUES?;:STAT:QUES:POW?`, 1 round trip; single: unchanged |
| Per write | the settings commands (one checked round trip each) + one settings query read-back | unchanged; a `continuous` false write while sweeping adds `INIT:CONT OFF` (1 unchecked write, no read-back); a write that sent settings commands while sweeping stamps the time (§2c) |

The continuous status poll reads `;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?` with the flags (one round trip, four values) and the
settings query reads `DISP:TRAC:Y?`; neither adds a command per frame.

## 3. Quirks

- **Settings persist between sessions** (§2b). The sweep time is coupled: 0.25 s at span 10 MHz with RBW 100 kHz, 0.02 s at 2 MHz with RBW 30 kHz (`fsh_spectrum.jsonl`
  lines 22, 69); v1's minimum 0.069 s does not hold for auto (M3: 0.02 s in auto at 2 and 2.5 MHz with RBW 30 kHz, 0.022 s at 4 MHz; manual 0.01 s is refused, 0.1 s is accepted in zero span).
- **Detector and trace mode.** None of the four trace modes changes the detector (M8: from `NEG` and from `RMS`). `DET?` answers `APE`, `POS`, `NEG`, `SAMP`, `RMS` as written (M9).
- **Level offset.** `DISP:TRAC:Y:RLEV?` includes the offset: reference level −30 dBm with offset 3 dB reads −27 dBm.
- **Coupling.** With VBW auto on, VBW is 10 × RBW (1 MHz at RBW 100 kHz, 300 kHz at 30 kHz); the sweep time follows RBW and span (RBW 3 kHz at 2 MHz span: 0.223 s).
- **No battery on mains.** `SYST:POW:STAT?` answers `99.1e+36` with `SYST:POW:SOUR?` `ADAP` (`fsh_settings.jsonl` lines 24–26). Above 9.9e37 is `std::monostate`;
  another number outside 0–100 is `Error{Code::device_error}`.

## 4. Schema

P7a implements the rows marked P7a. Commands are as sent (§2); "field n" is a field of the settings query. Ranges are for display; the plugin enforces none. The schema
is the same in every mode: a mode change, also from the front panel, is a `changed` value of `mode` (device model §7 does not apply). No groups.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (`SAN`), `network_analyzer` (`NAN`), `other`; only `analyzer` writable | rw | yes | `device.mode` | `INST?` / mode switch (§2b) | P7a |
| `sweep.start`, `sweep.stop` | real, Hz | 0 to the highest frequency (§2a) | rw | yes | `spectrum.start`, `spectrum.stop` | center ∓ span/2 / window rule (§2c) | P7a |
| `sweep.center`, `sweep.span` | real, Hz | center 9 kHz to the highest; span 0 or 10 Hz to the highest | rw | yes | `spectrum.center`, `spectrum.span` | fields 1, 2 / `FREQ:CENT`, `FREQ:SPAN` | P7a |
| `sweep.points` | integer | `allowed` 631 | rw | yes | `spectrum.points` | constant | P7a |
| `rbw`, `rbw.auto` | real, Hz; boolean | `allowed` 1, 3, 10, 30, 100, 300, 1k, 3k, 10k, 30k, 100k, 200k, 300k, 1M, 3M, 5M (v1) | rw | yes | `spectrum.rbw` | fields 3, 4 / `BAND`, `BAND:AUTO` | P7a |
| `vbw`, `vbw.auto` | real, Hz; boolean | `allowed` 1, 3, 10, 30, 100, 300, 1k, 3k, 10k, 30k, 100k, 300k, 1M, 3M (v1) | rw | yes | `spectrum.vbw` | fields 5, 6 / `BAND:VID`, `BAND:VID:AUTO` | P7a |
| `detector` | choice | `auto_peak` (`APE`, tag_value `peak`: positive peaks only, v1), `peak` (`POS`), `neg_peak` (`NEG`), `sample` (`SAMP`), `rms` (`RMS`) | rw | yes | `spectrum.detector` | field 7 / `DET` | P7a |
| `trace[1].mode` | choice | `clear_write` (`WRIT`), `max_hold` (`MAXH`), `min_hold` (`MINH`), `average` (`AVER`) | rw | yes | `spectrum.trace_mode` | field 8 / `DISP:TRAC:MODE` | P7a |
| `trace[1].average_count` | integer | 1–999 (v1) | rw | yes | `spectrum.average_count` | field 9 / `SWE:COUN` | P7a |
| `ref_level`, `ref_level.offset` | real, dBm; dB | −120 to 30; −200 to 200 (v1) | rw | yes | `spectrum.ref_level` | fields 10, 11 / `DISP:TRAC:Y:RLEV`, `…:OFFS` | P7a |
| `display.range` | real, dB | 1 to 150 (measured 2026-12-11; the FSH rounds to whole dB) | rw | no | `spectrum.display_range` | field 21 / `DISP:TRAC:Y` | P5f |
| `attenuation`, `attenuation.auto` | real, dB; boolean | 0 to 40, step 5 (v1; the same with the preamp, M2) | rw | yes | `spectrum.attenuation` | fields 12, 13 / `INP:ATT`, `INP:ATT:AUTO` | P7a |
| `preamp` | boolean | | rw | yes | `spectrum.preamp` | field 14 / `INP:GAIN:STAT` | P7a |
| `sweep_time`, `sweep_time.auto` | real, s; boolean | min 0.02 s in auto, manual below 0.02 s refused (M3), max 1000 (v1) | rw | yes | `spectrum.sweep_time` | fields 15, 16 / `SWE:TIME`, `SWE:TIME:AUTO` | P7a |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; false: `INIT:CONT OFF` while sweeping, measures only when armed; true: `acquire` reads the continuously running sweep (§2d) | P7a |
| `options`; `power_source` | text; choice | `mains` (`ADAP`), `battery` (`BATT`) | r | no | | `*OPT?` at open; `SYST:POW:SOUR?` | P7a |
| `battery_percent` | real, % | 0–100; `std::monostate` when none | r | no | | `SYST:POW:STAT?` | P7a |
| stream `spectrum` | `trace[1]` dBm vs Hz (zero span: s) | | | | | continuous: `INIT:CONT ON`, `FORM REAL,32` (held across the frames), `TRAC:DATA? TRACE1`, `FORM ASC` + `INIT:CONT OFF` at idle/close; armed: `*CLS;:INIT;*OPC`, `*ESR?`, `TRAC:DATA? TRACE1` | P7a |
| `generator.output`, `generator.level` | boolean; real, dBm | network analyzer −40 to 0 dBm, 1 dB steps (v1); off in `SAN` (v1 `fsh_plugin.cpp:885`) | rw | yes | `generator.*` | `SOUR:TG:POW` | P7b |
| `trigger.source`, `trigger.slope`, `input_impedance`, `reference_source` | choices; real, Ω | `free_run`/`external`; `rising`/`falling`; 50, 75; `internal`/`external` (v1) | rw | yes | | fields 17–20 / `TRIG:SOUR`, `TRIG:SLOP`, `INP:IMP`, `ROSC:SOUR` | P7b |
| network analyzer: `sweep.start/stop` (100 kHz to min(8 GHz, top)), `if_bandwidth`, `generator.level`, stream `s_parameters` | | | | | | `INST NAN`, `FREQ:STAR`, `FREQ:STOP`, `BAND`, `SOUR:TG:POW`, `MEAS:MODE VECT`, `MEAS:FORM MPH` (v1) | P7b |
| markers, native measurements, other modes, DTF, power meter | | not in the sources | | | | | P7b or later |

## 5. Safety and tests

### Safety ([bench rules](../development/hardware_bench.md))

- P7a switches no generator on; its only generator command is `SOUR:TG:POW -40` (§2b). Port 2 → 10 dB attenuator → port 1 stays cabled; sweep tests see the noise floor.
- `AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen` sends `INST NAN` and then `SOUR:TG:POW -40` on a raw `TcpSocket`. In between, for under a second, the generator runs
  at its kept level: at most 0 dBm (v1 range), −10 dBm at port 1 (rule 1). In `SAN` the generator is off.
- Every fixture's teardown, also on failure, closes the device. The network-mode test's teardown then opens with `open_fsh` once more (its mode switch leaves `SAN`,
  generator off) and closes (rule 4).

### Measurements recorded in P7a

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| M1 | `BAND:AUTO OFF`, `BAND:VID:AUTO OFF`, `INP:ATT:AUTO OFF`, `SWE:TIME:AUTO OFF` accepted (v1 sent only `ON`); a lone value's effect on its auto switch | `AFshReadsBackEverySetting` | §2c (accepted; a lone value switches its auto off) |
| M2 | RBW 4 kHz, attenuation 7 dB: rounded, clamped or refused; attenuation range with the preamp on; span 30 GHz: refused (queue text) or clamped | same | §2c, §4, §5 (rounded: 3 kHz, 5 dB; 40 dB with preamp; 30 GHz refused) |
| M3 | Minimum sweep time (auto, manual); zero-span axis | same, `AFshSweepsInZeroSpanAndWithAnAverage` | §4, §2d (auto 0.02 s; axis 0 to the sweep time) |
| M4 | `*ESR?` latency during a 10 s sweep | `AFshSweepOfTenSecondsReportsProgress` | §2 (median 28 ms, maximum 815 ms) |
| M5 | A second TCP connection while one is open: accepted? effect on the first | `AFshIsDiscoveredAndIdentified` | §1 (accepted, harmless) |
| M6 | Durations at sweep time 0.02 s, 0.1 s, 10 s and count 4: the 0.3 s constant | the sweep tests (P7a, single measurement mode; the 0.02 s count-1 duration is a P7a measurement no current test repeats) | §2d (1.24, 0.72, 10.75, 1.84 s) |
| M7 | A settings query during a sweep leaves it running | `AFshSweepOfTenSecondsReportsProgress` | §2c (it does) |
| M8, M9 | Which trace modes change the detector; `DET?` replies for `APE`, `NEG`, `SAMP` | `AFshReadsBackEverySetting` | §3 (none; the names as written) |

### Unit tests (suite `Fsh`, `rfbench_ut_fsh`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/fsh/` with `fsh_device.hpp/.cpp`, `plugin.cpp`, `tests/ut_fsh.cpp`, `tests/hw_fsh.cpp`, `tests/data/`.
- **Recordings.** `tests/data/<HardwareTest>.jsonl` is a copy of the file that hardware test recorded; `<HardwareTest>.<edit>.jsonl` when a second edit of it is needed.
  Every file is recorded by its hardware test with the 21-field settings query and the four-value status poll; the edits
  below are applied to those files. `AFshSweepsOnce` is a continuous-mode session; the `.late` and `.lostreply` edits hang on the single-measurement session
  `AFshSweepsInZeroSpanAndWithAnAverage`. In `AFshSweepsOnce.quiet` 5 quiet lines sit between the first `TRAC:DATA? TRACE1` write and its reply's `rx`.
  Allowed edits: (a) `{"dir":"quiet"}` lines (each times out one read: a 50 ms `Scpi::read_reply` slice consumes six quiet lines — five 10 ms parts and the final
  0 ms read; the continuous trace block is read from
  the stream directly in 50 ms `read_until("\n")` slices, where one quiet line times out a whole chunk read — a chunk is recorded as one `rx` line and quiet lines
  sit between the chunks, or before the block when it arrives as one `rx`); (b) deleting `*ESR?` polls answered `0` (tx and rx), and in the close test the unanswered `*ESR?` before `ABOR`; (c) deleting
  unanswered `INST?` polls of a mode switch beyond the first two (each kept one costs 1 s); (d) the one reply edit of `AnFshPollsStatusAtItsInterval`. Replay requires
  every write to equal the next `tx` line, so a test that ends without `Error` proves the plugin sent the recorded lines.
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
| `FshRepliesOfAnotherShapeAreDeviceErrors` | none | `parse_fsh_settings` of the §2 example with 20 fields, `x` in field 1, `XYZ` in field 7, `x` in field 21 → `device_error`; 630 trace values and `SYST:POW:STAT?` `150` → `device_error`; `parse_fsh_real32_trace` of a reply with another header, a byte count other than 2524 and a length other than 2531 bytes → `device_error`; `fsh_flags("1024;4")` both flags, `"16;0"` uncalibrated only, `"0;0"` none; `parse_fsh_poll("1024;4;-30;100")` both flags, −30 dBm, 100 dB, and three fields → `device_error` |
| `AnFshAtAConfiguredAddressIsDiscovered` | loopback | one entry: label `R&S FSH20`, serial `120655/030`, `in_use` false; the server got only `*IDN?`; `fsh:LOCALHOST:<p>` and `fsh:localhost:<p>` together: one entry, one connection |
| `AConfiguredAddressThatIsNoFshOrSilentIsNotListed` | loopback | Keysight reply, closed port, silent server (deadline now + 1 s): nothing listed; returns within deadline + 0.2 s |
| `AnOpenFshIsListedInUseWithoutConnecting` | loopback | address in `context.open`: `in_use` true, label `R&S FSH`, zero connections |
| `DiscoveryTouchesNoOtherPluginsAddress` | loopback | configured `tinysa:/dev/x`, `sim:analyzer`: no entry, zero connections |
| `AnFshOnUsbIsListedWithoutConnecting` | none | `UsbDevice{0x0aad, …, product "FSH20"}` → `fsh:172.16.10.10`, `R&S FSH20 on USB`; vendor 0x0483 or product `FSH5` → nothing |
| `AnotherInstrumentFailsOpen` | loopback | `Driver::open("fsh:127.0.0.1:<p>")` against the Keysight reply: `unsupported`, the §2b message; the server got only `*IDN?` |
| `AnFshOpens` | `AFshOpens` | label `R&S FSH20 (V3.50)`; `options` `K40,K42,K43,K15,K16`; `mode` `analyzer`; `continuous` true; sequence 1; `read({})` has every readable id, `battery_percent` `monostate` on mains |
| `AnFshOpenedInNetworkModeSwitchesToTheAnalyzer` | `AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen`, (c) | sent: `SOUR:TG:POW -40`, `SYST:ERR?`, `INST SAN`, polls, `*CLS` after `SAN`; one `busy_until`, then `not_busy`; label and `mode` as `AnFshOpens` |
| `AnFshThatStaysInTheNetworkModeFailsOpen` | same, (c) | `mode_switch_limit` 50 ms: `timeout` within 0.5 s, `not_busy` called; with `close` at the first stop check after `INST SAN`: `cancelled` within 50 ms, `not_busy` called |
| `AnFshWritesAndReadsBackEverySetting` | `AFshReadsBackEverySetting` | each write: outcome and value as the recorded read-back (M2 values); `changed` holds the read-back differences; the sequence rises by one per write with a `shapes_data` command, not for `continuous` or `mode` `analyzer` |
| `AnFshSpanBeyondTheModelIsReportedAsTheFshAnswers` | same, its last write | `sweep.span` 30 GHz with `sweep.center` 433.92 MHz: per M2, `rejected` with the `Scpi::command` message and the center `applied`, or `coerced`; no `Error` |
| `AnFshWriteAppliesEntriesInTheDocumentedOrder` | `AFshWritesEverySettingInOneWrite` | sent commands in the §2c order; results in request order |
| `AnFshWriteThePluginRefusesSendsNothing` | `AFshOpens` | after open, one write: `mode` `network_analyzer`, `options`, `foo`, `rbw` `"x"`: all `rejected`, nothing sent |
| `AnFshWritesAndReadsBackTheDisplayRange` | `AFshWritesAndReadsBackTheDisplayRange` | write `display.range` 50: `applied`, the read-back 50; the write's settings-query read-back carries field 21 |
| `AnFshWindowWithStartAboveStopIsCoerced` | `AFshCoercesAWindowWithStartAboveStop` | write `sweep.start` above `sweep.stop`: the entries `coerced`, `FREQ:SPAN 10.000` and `FREQ:CENT` sent with the window collapsed onto the written edge (span 10 Hz); write `sweep.stop` below `sweep.start`: coerced likewise; the read-back equals the collapsed window |
| `AnFshContinuousStatusPollReportsADisplayChange` | `AFshContinuousStatusPollSeesADisplayChange` | replay with the test's `status_interval`: the poll that reads the changed `DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?` values reports `changed` with `ref_level` and `display.range`, the sequence raised by one (`ref_level` is `shapes_data`); the next poll, unchanged, reports nothing |
| `AnFshContinuousSweepBecomesAFrame` | `AFshSweepsOnce` | sent after the window write: `INST?`, `INIT:CONT ON`, `FORM REAL,32`, the trace query — asked again while the device's trace is not ready (§2d step 4) — and `FORM ASC`, `INIT:CONT OFF` (idle); 631 floats in dBm; `x` Hz equals the window; provenance has every `shapes_data` id; `time_start <= time`; flags false; no `*ESR?` and no `*CLS;:INIT;*OPC` anywhere; the call ends with `INIT:CONT OFF` (idle) |
| `AnFshCloseDuringAContinuousWatchLeavesTheInstrumentSweepingOff` | `AFshSweepsOnce` | `close` at the first stop check after the first `TRAC:DATA? TRACE1` write: `cancelled`, the pending read is left as it is; destroying the device: the spy's last entries are the writes `FORM ASC` and `INIT:CONT OFF` |
| `AnFshSweepInZeroSpanAndWithAnAverage` | `AFshSweepsInZeroSpanAndWithAnAverage` | each measurement armed with `single_sweep` as the hardware test does (a call that sends nothing): first frame: `x` in `s`, 0 to the sweep time; second: one `INIT`, one frame, provenance `average` and 4 |
| `AnFshLongSweepReportsProgressAndNoBusy` | `AFshSweepOfTenSecondsReportsProgress`, (b) keeping 20 polls per measurement | phase 1: `report` fractions never decrease, ≤ 0.99; `busy_until` never called; the frame arrives |
| `AnFshPauseDuringASweepLeavesItPending` | `AFshSweepsOnce.quiet`, (a) 5 lines between the first `TRAC:DATA? TRACE1` write and its reply's `rx` | `pause` at the first stop check after the first `TRAC:DATA? TRACE1` write (the block read has not started): the call returns `Ok` at once on the pause — it ran the step-3 wait (~120 ms at the recorded sweep time) before the write; next call: the spy's next entry is the reply's first read (the pending query is read, not re-written before its reply), the frame arrives after the device's trace is ready (§2d step 4); one `INIT:CONT ON`; stop checks ≤ 50 ms apart |
| `AnFshCloseDuringASweepReturnsAtOnceAndTheDestructorOnlyAborts` | `AFshCloseDuringASweepReturnsWithin200Ms`, (b) every `*ESR?` line after the first reply deleted | `close` after `*ESR?` k = 1: `cancelled` within 50 ms; destroying the device: the spy's last entry is the write `ABOR`, no read after it |
| `AnFshWriteDuringASweepAbortsItAndDropsTheFrame` | `AFshSweepOfTenSecondsReportsProgress`, (b) as above | phase 3: `ABOR`, `*CLS` sent before `BAND 10000`; sequence +1; `single_sweep` re-arms as the hardware test does; the next frame has the new sequence and `rbw` 10 kHz; no frame between |
| `AnFshWriteOfContinuousAndReadDuringASweepKeepIt` | same | phases 2 and 4: `read({})` returns values, no `ABOR`; the paused measurement's frame arrives with no second `INIT` |
| `AnFshWithContinuousOffMeasuresOnlyWhenArmed` | same | phase 4: `pause`; the write of `continuous` false keeps the pending measurement and its frame arrives; `acquire` with `continuous` false and not armed sends only `INST?` and returns `Ok`; after `single_sweep` one frame; the next call none |
| `AnFshPollsStatusAtItsInterval` | `AFshOpens.status`, (d) field 10 of the status poll's settings reply set to `-20` | first `acquire`: sent `INST?`, settings query, power queries; `changed` has `ref_level` −20 with sequence 2; second: only `INST?`, no `changed`. Plain `AFshOpens` (`AnUnchangedStatusReportsNothing`): first `acquire` reports no `changed` |
| `AnFshSweepOlderThanItsLimitReturnsATimeoutWithoutAbort` | `AFshSweepsInZeroSpanAndWithAnAverage.late`, (a) 102 lines before the first measurement's first `*ESR?` reply | `sweep_limit_floor` 0, T = read-back sweep time + 0.3 s (0.4 s at 0.1 s): `timeout` after 2T to 2T + 0.11 s; no `ABOR` in the spy before the device is destroyed |
| `AnFshReplyLostAfterTheStatusQueryEndsTheMeasurement` | `AFshSweepsInZeroSpanAndWithAnAverage.lostreply`, (a) 800 lines after the first measurement's `STAT:QUES?` write | first `acquire`: `timeout` after 5 s to 5.2 s; second `acquire`: its first write is `INST?` (no `*ESR?` poll) |
| `NoFshRecordingContainsAnUnlistedCommand` | every file in `tests/data` | each `tx` line is a command of §2 (the list holds `INIT:CONT ON`, `FORM REAL,32`, `DISP:TRAC:Y` and the four-value continuous status poll as well) and none of "never send" |
| `ATraceHostSeesEveryExchange`, `AHostBelowTraceSeesNoExchange` (suite `FshTrace`) | `AFshOpens` | a host that keeps `trace` sees `> ` and `< ` lines; a host below `trace` sees no traffic line |

### Hardware tests (suite `FshHardware`, `rfbench_hw_fsh`)

- Label `hardware`, `TIMEOUT 120`; the runner test `hardware;hw_long` (two `gtest_discover_tests` calls, as `plugins/tinysa/CMakeLists.txt`). Each test skips unless
  `RFBENCH_HARDWARE=1` and `RFBENCH_FSH_HOST` are set, and a test whose FSH does not answer `*IDN?` within 5 s of the fixture's probe skips with a message
  naming it (plan P5h); the address is `fsh:$RFBENCH_FSH_HOST`. Tests connect a `TcpSocket`, wrap it with `record` into
  `$RFBENCH_RECORD_DIR/<test>.jsonl` when that is set, and call `open_fsh` with `status_interval` 1 h unless stated.
- **Standard write** after open, one write, in the recording: `sweep.center` 433.92 MHz, `sweep.span` 2 MHz, `rbw.auto` false, `rbw` 30 kHz, `vbw.auto` true,
  `trace[1].mode` `clear_write`, `trace[1].average_count` 1, `ref_level` −30 dBm, `attenuation.auto` false, `attenuation` 10 dB, `preamp` false, `sweep_time.auto` true
  (0.02 s read back, `fsh_spectrum.jsonl` line 69). A write returns within 15 s, a read within 3 s.

Every test is level 1: it needs only the FSH at `RFBENCH_FSH_HOST` (plan P5h; P7b adds the FSH's level-2 test, `RFBENCH_FSH_LOOPBACK_DB`).

| Test | Level | What it does and expects |
| --- | --- | --- |
| `AFshIsDiscoveredAndIdentified` | 1 | `discover` with `configured = {address}`: one entry, label starts `R&S FSH20`, serial non-empty; `Driver::open(address)` succeeds; while open, a raw second connection sends `*IDN?`: reply or refusal logged, then a `read({})` on the open device succeeds (M5) |
| `AFshOpens` | 1 | `status_interval` 1 s: label `R&S FSH20 (<firmware>)`; `mode` `analyzer`; `sweep.points` 631; `read({})` has every readable id; write `continuous` false; after 1.1 s `acquire` returns `Ok`, then `acquire` once more returns `Ok` |
| `AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen` | 1 | raw `TcpSocket`: `INST NAN`, `INST?` every 1 s until `NAN` (≤ 20 s), `SOUR:TG:POW -40`, close; `open_fsh`: `busy_until` called once, open returns in 10–20 s, `mode` `analyzer` |
| `AFshSweepsOnce` | 1 | standard write (continuous stays true); `acquire` until one frame — the continuous mode: `INIT:CONT ON`, `FORM REAL,32`, one sweep time + 100 ms, `TRAC:DATA? TRACE1` (asked again while the device's trace is not ready, §2d step 4), idle: `FORM ASC`, `INIT:CONT OFF`: 631 finite levels, `x` equals the window, median below −80 dBm (v1 trace: −99 to −90 dBm, median −94.4), flags false; duration logged |
| `AFshSweepsInZeroSpanAndWithAnAverage` | 1 | standard write, `continuous` false, `sweep.span` 0, `sweep_time.auto` false, `sweep_time` 0.1 s, `single_sweep`: one frame, `x` in `s`, 631 values; then `sweep.span` 2 MHz, `sweep_time.auto` true, `trace[1].mode` `average`, count 4, `single_sweep`: one frame, provenance has both (M3, M6) |
| `AFshReadsBackEverySetting` | 1 | standard write; one write per entry, each read back: center 433.5 MHz; span 4 MHz; start 433 MHz; stop 435 MHz (the window ends at 433–435 MHz); RBW 30 kHz, 4 kHz; `rbw.auto` true, a lone RBW 100 kHz, `rbw.auto` false; VBW 10 kHz; `vbw.auto` true, false; `ref_level` −30; offset 3, 0; attenuation 10, 7; `attenuation.auto` true, a lone attenuation 10, false; preamp true (attenuation range: also 40 dB), false; `sweep_time` 0.0001, 0.001, 0.01 s (manual minimum), 0.5 s; `sweep_time.auto` true; every detector, then every trace mode each preceded by detector `neg_peak` (M8); count 4; `continuous` false, true; `mode` `analyzer`; last: `sweep.center` 433.92 MHz with `sweep.span` 30 GHz; outcomes logged (M1–M3, M8, M9) |
| `AFshWritesEverySettingInOneWrite` | 1 | one write: the standard entries with `vbw.auto` false, plus `vbw` 10 kHz, `detector` `rms`, `ref_level.offset` 0, `mode` `analyzer`, `continuous` true, in the reverse of the §2c order: all `applied` or `coerced` |
| `AFshSweepOfTenSecondsReportsProgress` | 1 | standard write, `continuous` false, `sweep_time.auto` false, `sweep_time` 10 s; every measurement is armed with `single_sweep`. Phase 1: one frame after 0.5–1.5 × T; ≥ 10 `report`s, non-decreasing, ≤ 0.99; no `busy_until`; `*ESR?` latencies logged (M4). Phase 2: `pause` 2 s after `INIT`; `read({})` within 3 s (M7); `acquire`: that frame arrives. Phase 3: `pause` 2 s after `INIT`; write `rbw` 10 kHz within 5 s, sequence +1; `single_sweep`; `acquire`: the first frame has the new sequence and `rbw` 10 kHz. Phase 4: `pause` 2 s after `INIT`; write `continuous` false (a write that changes nothing keeps the pending measurement); `acquire`: that frame arrives; `acquire`: no frame; `single_sweep`; `acquire`: one frame |
| `AFshCloseDuringASweepReturnsWithin200Ms` | 1 | standard write, `continuous` false, `sweep_time.auto` false, `sweep_time` 30 s, `single_sweep`; `acquire` on a thread; 2 s after `INIT`, `close`: returns within 200 ms; destroying the device within 200 ms |
| `AFshDeliversAtLeastTwoFramesPerSecondInContinuousMode` | 1 | standard write (sweep time 0.02 s read back); a `DeviceRunner` with a `SteadyClock` watches for 10 s; a `write` of `rbw` 10 kHz during the run; ≥ 20 frames; every frame after the first one following the write has the write's settings sequence or later; the recording (`$RFBENCH_RECORD_DIR/<test>.jsonl`) shows no `*ESR?`, one `TRAC:DATA? TRACE1` read per delivered frame with `FORM REAL,32` written once after `INIT:CONT ON` or an abandoned read (§2d step 4), plus the reads that found the device's trace not ready after `INIT:CONT ON` or the write, plus at most one read the `rbw` write interrupted and dropped |
| `AFshRunsInARunnerForSixtySeconds` (`hw_long`) | 1 | standard write, then a `DeviceRunner` (the frames of the first 15 s are continuous reads): ≥ 1 frame within 15 s; a `write` of `rbw` 10 kHz during acquisition delivers its values (the `rbw` write drops a frame held from a read it interrupted); at 15 s `continuous` false: no frame from a new measurement until 55 s — a frame held from a read in progress may arrive right after this write, because `continuous` is no `shapes_data` value; never `unresponsive`; the settings sequence never decreases |
| `AFshWritesAndReadsBackTheDisplayRange` | 1 | write `display.range` 50: read back 50 (`applied`); restore the value read at the start and read it back |
| `AFshCoercesAWindowWithStartAboveStop` | 1 | write `sweep.start` above `sweep.stop`: the entries `coerced`, the FSH holds the window [start, start + 10 Hz]; write `sweep.stop` below `sweep.start`: `coerced`, it holds [stop − 10 Hz, stop]; restore the window |
| `AFshContinuousStatusPollSeesADisplayChange` | 1 | `status_interval` 300 ms, a continuous watch: after the first poll a second raw connection writes `DISP:TRAC:Y:RLEV -40` and `DISP:TRAC:Y 80`; the next poll reports both with `changed`, the sequence raised by one; restore both values |
