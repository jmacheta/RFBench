# Plugin `librevna`: LibreVNA through LibreVNA-GUI

Step P5r implements the spectrum analyzer mode, the network analyzer (VNA) mode, the device status and the read-only generator mode; calibration, the tracking generator and
the generator output come later (§4). The LibreVNA has no command interface of its own. The plugin drives the SCPI server of LibreVNA-GUI v1.6.5, which it starts headless
or finds already running.
Facts marked "guide" come from the LibreVNA SCPI Programming Guide of LibreVNA-GUI v1.6.5 (`Documentation/UserManual/ProgrammingGuide.tex`), "source" from the GUI's source of the same
version (`Software/PC_Application/LibreVNA-GUI/`), "recorded" from sessions recorded on the bench unit. What only a bench measurement can settle is listed in §6 (Q1–Q18) and
nowhere else.

## 1. Identity and connection

- The device is a LibreVNA (USB `1209:4121`) behind LibreVNA-GUI. The GUI holds the USB device, so one GUI serves one LibreVNA at a time; the plugin talks SCPI over a TCP
  connection to the GUI's SCPI server, lines ending `\n`. The server accepts one connection: a second connection closes the first (guide, SCPI Server Configuration). It
  listens on every interface, with no authentication (source `tcpserver.cpp`: `QHostAddress::Any`); the plugin connects to `127.0.0.1` when it started the GUI.
- Address, two forms (`parse_address`, device model §1, gives the locator):
  - `librevna:<serial>[?record=<file>]`, e.g. `librevna:209D30805532`. The plugin starts its own LibreVNA-GUI (§2b) for that LibreVNA. This is the default: the code finds the
    GUI, a free port and a private configuration, so a user's GUI settings stay untouched and nothing is configured by hand.
  - `librevna:<host>:<port>[?record=<file>]`, e.g. `librevna:127.0.0.1:19542`. The plugin attaches to a LibreVNA-GUI that is already running (a user's GUI window, a GUI on
    another machine); 19542 is the GUI's default SCPI port (guide; the installed GUI's configuration holds `SCPIServer.enabled=true`, `SCPIServer.port=19542`).
  A locator without `:` is a serial: non-empty, letters and digits only. A locator with one `:` is `<host>:<port>`: `<host>` a non-empty name or IPv4 address, `<port>` decimal
  1–65535 and required. Anything else, an empty part, a second `:` or an option other than `record` is `Error{Code::invalid_argument}` naming the part. Pure function
  `Result<LibreVnaLocator> parse_librevna_locator(std::string_view)`, `struct LibreVnaLocator { std::string serial; std::string host; std::uint16_t port; }` (`serial` empty for
  the attach form, `host` empty and `port` 0 for the serial form). `record=<file>` wraps the SCPI stream with `transport::record`; a recording replays through the attach form's
  code path with the GUI-start step left out (§5).
- `*IDN?` answers `LibreVNA,LibreVNA-GUI,<serial>,<GUI version>`; the serial is `Not connected` while no LibreVNA is connected (guide; recorded: `LibreVNA,LibreVNA-GUI,Not
  connected,1.6.5`). Pure function `bool is_librevna_idn(std::string_view)`: exactly 4 comma-separated parts, the first two `LibreVNA` and `LibreVNA-GUI`.
- Bench unit: serial `209D30805532` (the serial of `DEV:LIST?` equals the USB serial; recorded), hardware `1 Rev.B` (`DEV:INF:HWREV?`), firmware and GUI `1.6.5`, 0–6 GHz,
  −40 to 0 dBm, RBW 13–111500 Hz (recorded). The LibreVNA is not on the USB bus as of 2026-12-12 ([bench](../development/hardware_bench.md)); port 1 → 3 dB attenuator →
  LibreSDR RX1A.
- LibreVNA-GUI v1.6.5 is found, in this order, on `PATH`, in `~/.local/bin`, `/usr/local/bin`, `/usr/bin` and `/opt/LibreVNA-GUI` (the bench has `~/.local/bin/LibreVNA-GUI`).
  Without it the serial form fails with `Error{Code::unsupported}` naming the folders.

### Discovery

`discover` opens no socket and starts no process (device model §10): a connection to a GUI closes the connection of whoever uses it.

1. Each `context.usb` entry with vendor `0x1209`, product `0x4121` and a non-empty serial is listed `Found{"librevna:<serial>", "LibreVNA <serial>", <serial>, in_use}` when
   LibreVNA-GUI is installed (no GUI, no device can be opened); `in_use` when the address is in `context.open`. A LibreVNA that another program holds is not detected here (§2b
   step 5 fails with `busy`).
2. Each `context.configured` entry of plugin `librevna` whose locator parses to the attach form is listed `Found{address, "LibreVNA-GUI <host>:<port>", "", in_use}`; entries
   with the same host (case-insensitive) and port are one, the first spelling is listed. A configured serial form is listed only through step 1.
3. No port is probed, no address guessed.

## 2. Command protocol

- `transport::Scpi` with `ScpiDialect{"\n", "*ESR?", ScpiErrors::event_status, 5 s}`. The GUI has no error queue: it sets bit 5 (command error) of the event status register
  for an unknown command, a refused parameter or a failed query, and bit 4 (execution error) for a refused action; `*ESR?` returns the register and clears it (guide; source
  `scpi.cpp`). `Scpi::command` writes a command, then reads `*ESR?`; a non-zero value other than bit 0 is `Error{Code::device_error}`. A query that fails gets **no reply**
  (source `scpi.cpp`: the failing result is not printed); `Scpi::query` then reads `*ESR?` and returns `Code::device_error` instead of waiting out the timeout.
  `Scpi::query` discards unread input before it writes.
- `is_aborted` as in device model §4.1: in `open`, `read` and `write` an abort returns `Error{Code::cancelled}`; there only `close` occurs.
- Names. The GUI matches a command word if it equals the full name or the capital letters of the manual's spelling, case-insensitively, and nothing in between (source
  `SCPI::match`); the plugin sends the short form (`SA:ACQ:RBW`, recorded). A parameter that is a number is read as a double and, for frequencies and counts, truncated to an
  integer (source `paramToULongLong`): the plugin sends integers for Hz and counts and `%g` for dB values. Replies: numbers by `QString::number`, six significant digits unless
  the command prints `f`, 0 (sweep frequencies, so `VNA:FREQ:START?` is exact and `GEN:FREQ?` prints `1e+09`, recorded); booleans `TRUE`/`FALSE`.
- Latency (recorded, local TCP): a checked command takes 0.1–1.6 ms, a query 0.02–0.1 ms, `DEV:LIST?` 27 ms, `DEV:CONN` followed by `DEV:CONN?` 39 ms, `DEV:MODE` 1–2 ms, a 1001-point spectrum
  trace reply 1.3 ms. The server answers queries during a sweep (`SA:ACQ:FIN?` 76 µs into a sweep).
- The plugin sends only the commands below; `NoLibreVnaRecordingContainsAnUnlistedCommand` checks every recording. Short forms; `X` is `VNA` or `SA`.

| Command | Reply, meaning |
| --- | --- |
| `*IDN?`, `*CLS`, `*ESR?` | §1; `*CLS` clears the register (no reply) |
| `DEV:CONN?`, `DEV:LIST?` | the connected serial or `Not connected`; the serials of the attached LibreVNAs, comma-separated (recorded: one serial) |
| `DEV:CONN <serial>`, `DEV:DISC` | connect, disconnect (unchecked: the answer is `DEV:CONN?`, §2b) |
| `DEV:MODE?`, `DEV:MODE <m>` | `VNA`, `GEN`, `SA`; no reply when no mode is active. A mode switch idles the device (source `Mode::deactivate`) |
| `DEV:INF:FWREV?`, `DEV:INF:HWREV?` | firmware (`1.6.5`) and hardware (`1 Rev.B`, recorded) as text |
| `DEV:INF:LIM:MINF?`, `MAXF?`, `MINPOW?`, `MAXPOW?`, `MINRBW?`, `MAXRBW?`, `MINIFBW?`, `MAXIFBW?`, `MAXP?` | the limits in Hz, dBm, Hz, Hz and points (`MAXP` is `MAXPoints`; recorded for the first six) |
| `DEV:STAT:ADCOVER?`, `DEV:STAT:UNLO?`, `DEV:STAT:UNLEV?` | `TRUE`/`FALSE`: ADC overload, PLL unlocked, output level error |
| `X:ACQ:SINGLE?`, `X:ACQ:SINGLE TRUE\|FALSE` | single sweep mode. `SINGLE TRUE` while it is `FALSE` also starts a sweep (source `SetSingleSweep`) |
| `X:ACQ:RUN`, `X:ACQ:STOP`, `X:ACQ:RUN?` | start a sweep and reset the averaging (source `Run`: `ConfigureDevice` resets the traces); stop it; `TRUE` while it runs |
| `X:ACQ:FIN?` | `TRUE` when the averaging has its configured number of sweeps: in single mode the sweep (all its averages) is complete, and the GUI stops itself (guide: "steady state"; source) |
| `X:ACQ:AVG <n>`, `X:ACQ:AVG?`, `X:ACQ:AVGLEV?` | sweeps averaged (moving average); sweeps acquired so far, `0` after a start (guide) |
| `X:ACQ:FREQ?` | the frequency the running sweep is at (guide); the progress |
| `X:TRAC:LIST?`, `X:TRAC:PARAM? <trace>` | the trace names, comma-separated (default `S11,S12,S21,S22` and `Port1,Port2`, guide); the trace's parameter (`S11`…`S22`, `PORT1`, `PORT2`) |
| `X:TRAC:DATA? <trace>` | VNA: `[<Hz>,<re>,<im>],…`; SA: `[<Hz>,<dBm>],…`; one line, no newline between points (guide; recorded for SA, 1001 points in 1.3 ms) |
| `VNA:SWEEP?`, `VNA:SWEEP FREQUENCY`, `VNA:SWEEPTYPE?`, `VNA:SWEEPTYPE LIN` | the sweep type (`FREQUENCY`/`POWER`) and spacing (`LIN`/`LOG`); written only by open (§2b) |
| `VNA:FREQ:START <Hz>`, `VNA:FREQ:STOP <Hz>`, `VNA:ACQ:POINTS <n>`, `VNA:ACQ:IFBW <Hz>`, `VNA:STIM:LVL <dBm>` and their `?` | the window, points, IF bandwidth, stimulus level; the GUI clamps a value outside the limits and sets no error (source `SetStartFreq`, `SetPoints`, `SetIFBandwidth`, `SetSourceLevel`) |
| `VNA:TRAC:NEW <name>`, `VNA:TRAC:PARAM <trace> <p>`, `VNA:TRAC:DEL <trace>` | create, set the parameter of, delete a trace (private GUI only) |
| `VNA:CAL:ACTIVE?` | the active calibration type, `None` without (source `Calibration::ACTIVE`) |
| `SA:FREQ:START <Hz>`, `SA:FREQ:STOP <Hz>`, `SA:ACQ:RBW <Hz>`, `SA:ACQ:WIND <w>`, `SA:ACQ:DET <d>`, `SA:TRAC:TYPE <trace> <t>` and their `?` | the SA window, RBW (clamped like the VNA values), DFT window `NONE`, `KAISER`, `HANN`, `FLATTOP`, detector `+PEAK`, `-PEAK`, `NORMAL`, `SAMPLE`, `AVERAGE` (recorded `+PEAK`), trace type `OVERWRITE`, `MAXHOLD`, `MINHOLD` |
| `SA:TRACK:EN FALSE`, `GEN:PORT 0` | tracking generator and generator output off (recorded) |
| `GEN:FREQ?`, `GEN:LVL?`, `GEN:PORT?` | the generator's settings (read only, §4) |

The guide's heading `SA:ACQuisition:RBW` gives the syntax `SA:ACQuisition:IFBW`; the GUI takes `RBW` (recorded, `SA:ACQ:RBW 10000` accepted).

**Never send:** `*RST` (resets the GUI and the connected device to defaults, stimulus −10 dBm); `DEV:UPDATE` (firmware update); `MAN:*` (manual hardware control: every hardware
component); `DEV:SETUP:SAVE`, `DEV:SETUP:LOAD?`, `VNA:CAL:SAVE`, `VNA:CAL:LOAD?`, `VNA:CAL:KIT:*` (they read and write files on the GUI's machine); `DEV:PREF`, `DEV:APPLYPREF` (GUI
preferences); `DEV:REF:IN`, `DEV:REF:OUT` (reference oscillator routing; a later step); `DEV:MODE GEN` and every `GEN:*` command except `GEN:PORT 0` and the `?` queries listed
(the generator is locked, §4); `GEN:PORT 1`, `GEN:PORT 2`, `SA:TRACK:EN TRUE`, `SA:TRACK:NORM:*` (outputs); `VNA:CAL:RESET`, `VNA:CAL:ADD`, `VNA:CAL:MEASURE`, `VNA:CAL:ACTivate`,
`VNA:DEEMB:*` (calibration and de-embedding change the data every later frame carries; a later step). This is policy; the sources do not list them. The plugin never opens a
serial port and never speaks to the LibreCAL (§5 Safety).

## 2a. Limits

Read at open: `DEV:INF:LIM:*` of §2. The plugin enforces none of them except the stimulus maximum: the GUI clamps the VNA, SA and IF values to the device's limits without an error,
so the plugin sends the number, reads it back and reports `coerced` (device model §4.2). Stimulus: the plugin's maximum is `min(MAXPOW, 0 dBm)`; a higher request is `coerced` to
it before anything is sent. The bench unit's range, and so the stimulus range, is −40 to 0 dBm.

## 2b. Open and close

`Driver::open` parses the address and calls `Result<std::unique_ptr<device::Device>> open_librevna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess>
gui, device::Host &host, device::Progress &progress, LibreVnaOptions options = {})`, with `struct LibreVnaOptions { std::chrono::milliseconds status_interval{10000}, stall_limit{60000};
std::filesystem::path private_folder; }`. The serial form first starts the GUI (below); the attach form connects `TcpSocket::connect(host, port, 3 s)`. Every wait of open checks
`progress.stop_requested()` at least every 50 ms and returns `Error{Code::cancelled}`, and an open that fails stops the GUI it started.

**Starting the GUI (serial form).** The plugin makes a private folder (`mkdtemp` in the temporary directory), writes `LibreVNA/LibreVNA-GUI.conf` into it with

```
[General]
Acquisition.alwaysExciteBothPorts=false
Startup.ConnectToFirstDevice=false
Startup.DefaultSweep.excitation=-40
Startup.Generator.level=-40
```

picks a free port on `127.0.0.1` and runs `LibreVNA-GUI --no-gui --port <port> --device <serial>` (guide; source `appwindow.cpp`) with `ChildProcess::start`, in the environment
`XDG_CONFIG_HOME`, `XDG_DATA_HOME`, `XDG_CACHE_HOME` = the folder and `QT_QPA_PLATFORM=offscreen`. Reasons: the folder keeps the user's configuration out (the installed GUI's
configuration auto-connects at start and holds other sweep settings); `Startup.ConnectToFirstDevice=false` keeps the GUI from connecting, and so from sweeping, before the plugin
has made it safe (recorded: the first reply is `Not connected`); `Acquisition.alwaysExciteBothPorts=false` limits the stimulus to the ports the traces need (the default is
`true`; source `preferences.h`); the two levels make anything that starts at the GUI's defaults start at −40 dBm; `--device` lets the GUI see no other LibreVNA. It then retries
`TcpSocket::connect` every 100 ms for at most 10 s: the process ending first is `Error{Code::device_error}` (`the GUI ended before its SCPI server started`), the limit
`Error{Code::timeout}`. The folder and the process go with the device.

Sequence (each a checked `Scpi::command` unless noted; a failed query or a checked command with an error bit fails open with `Error{Code::device_error}` carrying the `Scpi` message):

1. `*IDN?` (query). Not `is_librevna_idn`: `Error{Code::unsupported}`, message `this is no LibreVNA-GUI: it answers '<reply>' to *IDN?`; nothing more is sent.
2. `*CLS` (`Scpi::write`): a stale bit of another client would fail the first checked command.
3. Found state, kept for close: `VNA:ACQ:SINGLE?`, `SA:ACQ:SINGLE?`, `DEV:CONN?` (queries), `VNA:SWEEP?`, `VNA:SWEEPTYPE?` (attach form only; the private GUI starts in `FREQUENCY`
   and `LIN`).
4. Safety and remote operation, per mode `X` of `VNA`, `SA`: `X:ACQ:SINGLE TRUE` when step 3 read `FALSE`, then `X:ACQ:STOP`; then `GEN:PORT 0` and `SA:TRACK:EN FALSE`.
   - `X:ACQ:STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE` are safety: the GUI starts every mode with its sweep running (source `running = true`), so a sweep would start the moment the
     device connects; the plugin starts from no output and no sweep in any mode and starts sweeps only on request (§2d). A sweep of another client ends here.
   - `X:ACQ:SINGLE TRUE` is remote operation: only in single sweep mode does the GUI stop on the last point of a sweep (source `NewDatapoint`), so the trace is stable when the
     plugin reads it, and `X:ACQ:FIN?` marks the end of one sweep. In continuous mode `FIN?` stays `TRUE` and a read races the next sweep. It comes before `STOP` because it starts a
     sweep when it changes the mode; with a connected device that sweep runs for the time of two commands at the GUI's own level (never above the device maximum).
   - The attach form with a sweep type other than `FREQUENCY` or a spacing other than `LIN` (step 3) sends `VNA:SWEEP FREQUENCY`, `VNA:SWEEPTYPE LIN`: the plugin's frames have a
     frequency axis and the sweep window of §4 is a frequency window.
5. Connect: `DEV:CONN?` answered a serial (attach form, a GUI that is connected): nothing more. `Not connected`: `DEV:LIST?`; the serial form needs its serial in the list, else
   `Error{Code::disconnected}`, message `no LibreVNA <serial> on USB: LibreVNA-GUI lists '<list>'`; the attach form takes the first entry, an empty list is the same error.
   `DEV:CONN <serial>` (`Scpi::write`), `DEV:CONN?` (query), then `Scpi::check_errors`. An answer other than the serial is `Error{Code::busy}`, message `LibreVNA-GUI cannot
   connect the LibreVNA <serial>, which another program may use: it answers '<reply>'`. Open connected it, so close disconnects it.
6. Identity and limits: `DEV:INF:FWREV?`, `DEV:INF:HWREV?`, the nine `DEV:INF:LIM:*` queries of §2. `Schema::device_label` is `LibreVNA <hardware> (firmware <fw>, GUI <version>)`, e.g.
   `LibreVNA 1 Rev.B (firmware 1.6.5, GUI 1.6.5)`; the GUI version is the last field of `*IDN?`.
7. `DEV:MODE?` (query). `VNA` is `network_analyzer`, `SA` is `analyzer`, `GEN` is `generator`; open does not switch the mode.
8. The settings of that mode (queries), as §2c lists them, and its traces: `X:TRAC:LIST?` and `X:TRAC:PARAM? <trace>` for each name. A mode's trace table is read again when the
   plugin enters the mode. The VNA channels are the traces whose parameter is `S11`, `S21`, `S12`, `S22`; the SA channel is the trace with parameter `PORT1`. A mode without the
   trace it needs makes open fail with `Error{Code::unsupported}`, message `the GUI has no <S11|PORT1> trace`.
9. Serial form, VNA mode: the default traces `S12` and `S22` need port 2 excited, so `VNA:TRAC:DEL <S12 trace>` and `VNA:TRAC:DEL <S22 trace>` leave `S11` and `S21`: only port 1
   transmits (§5 Safety; `s_parameters.select` writes them back, §2c). The attach form deletes nothing: the traces are the user's.

After open: nothing pending, `continuous` true, settings sequence 1, `sweeping` false. The settings of the mode are what the GUI held; the serial form's GUI holds its defaults
(sweep 1 MHz–6 GHz, 501 points, IF bandwidth 1 kHz, stimulus −40 dBm with the configuration above; source `preferences.h`).

**Open classification** (device model §4.1). Reads: steps 1, 3, 6–8. Safety (state not restored): `X:ACQ:STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE`, and the deletion of the two
traces in step 9. Remote operation (restored at close in the attach form): `X:ACQ:SINGLE TRUE`, `VNA:SWEEP FREQUENCY`, `VNA:SWEEPTYPE LIN`, the connect in step 5. The private folder
and the GUI process are the plugin's own. Open sets no stimulus level, IF bandwidth, window, point count, RBW or detector: it reads them.

**Close.** The `Device` destructor reads nothing and checks nothing: it writes (`Scpi::write`, failures ignored) `VNA:ACQ:STOP`, `SA:ACQ:STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE`
(safety, always); in the attach form then `VNA:ACQ:SINGLE`, `SA:ACQ:SINGLE` back to the value step 3 read when open changed it, `VNA:SWEEP`, `VNA:SWEEPTYPE` back, `DEV:MODE` back to
the mode step 7 read when a write changed it, and `DEV:DISC` when step 5 connected; in the serial form `DEV:DISC`, then `ChildProcess::stop(100 ms)` (SIGTERM, then kill) and the
removal of the folder. It returns within 200 ms, also during a sweep (Q8). Settings the user wrote (window, level, …) stay; the sweep and the outputs stay off.

## 2c. Read, write, run

- `read(ids)` queries the device. The settings of the mode (open step 8) are 7 queries each: VNA `VNA:FREQ:START?`, `VNA:FREQ:STOP?`, `VNA:ACQ:POINTS?`, `VNA:ACQ:IFBW?`,
  `VNA:ACQ:AVG?`, `VNA:STIM:LVL?`, `VNA:CAL:ACTIVE?`; SA `SA:FREQ:START?`, `SA:FREQ:STOP?`, `SA:ACQ:RBW?`, `SA:ACQ:WIND?`, `SA:ACQ:DET?`, `SA:ACQ:AVG?`, `SA:TRAC:TYPE? <trace>`;
  generator `GEN:FREQ?`, `GEN:LVL?`, `GEN:PORT?`. `DEV:MODE?` for `mode`, `X:ACQ:RUN?` for `sweeping`, the three `DEV:STAT:*` queries for the status; `continuous`, the firmware, the
  hardware and the limits come from the plugin's copy. `read({})` and a read of every id also re-read the trace tables. A pending sweep stays pending.
- `write` applies the entries in the order below; results are in request order. An entry is `rejected` with a message naming the id and the reason when its id is unknown or
  read-only, its value has the wrong type, is not finite or is outside its choices, it is `sweep.points` other than 1001 in the analyzer mode, or it belongs to another mode than the
  current one's (`the LibreVNA is in the analyzer mode`), or it is `mode` = `generator` (`the generator is locked`) or any generator entry (`the generator is locked: the
  LibreVNA's generator output is not switched on by this plugin`). A refused command makes its entries `rejected` with the `Scpi::command` message. A number outside its range is
  `coerced` (device model §4.2): to the limits of §2a, which the GUI would clamp to as well.
- Order: (1) `mode`; (2) `s_parameters.select`; (3) the window; (4) `sweep.points`; (5) `rbw`; (6) `if_bandwidth`; (7) `detector`, `dft_window`; (8) `trace[1].mode`;
  (9) `trace[1].average_count`; (10) `generator.level`; (11) `continuous`: copy.
- **Mode.** `DEV:MODE <m>` (`VNA`, `SA`), after the safety writes `X:ACQ:STOP` of the mode left. The schema changes (device model §7): the entry is `applied`,
  `schema_changed` true, and the write reads the new mode's settings and traces (open step 8). `GEN` is never sent. A write that enters the network analyzer mode with the
  serial form has the traces of open step 9; the mode switch idles the device, and the plugin's `X:ACQ:STOP` before it makes sure nothing sweeps in the new mode.
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on (start, stop) of the last settings read: `start` keeps the stop, `stop` keeps the start,
  `center` keeps the span, `span` keeps the center. The result is one `X:FREQ:START <s>` and one `X:FREQ:STOP <e>`, in that order whatever the request: the GUI moves the stop up to a
  start above it, so `START` then `STOP` gives (s, e) for every s ≤ e (source `SetStartFreq`, `SetStopFreq`; Q12). A window the entries invert is `coerced` as device model §4.2 says:
  the written edge wins and the other edge moves onto it (the GUI's own rule; the smallest span is 0, zero span), and the entries are `coerced` with the window the GUI holds; a
  negative `sweep.span` rejects every window entry. A start or stop outside `MINF`..`MAXF` is `coerced` to it. Values are rounded to 1 Hz.
- **s_parameters.select** (serial form, network analyzer mode): `forward` has traces `S11` and `S21`, `full` also `S12` and `S22`. A change deletes the traces the new set does not
  have (`VNA:TRAC:DEL`) and creates the ones it needs (`VNA:TRAC:NEW <name>`, `VNA:TRAC:PARAM <name> <S12|S22>`, names `S12`, `S22`); the stream's channel set follows, a schema
  change. In the attach form it is read-only: `forward` when the GUI has `S11` and `S21` and no `S12` or `S22`, `full` when it has all four, `other` otherwise.
- **Pending sweep.** A write with an entry of a `shapes_data` parameter first sends `X:ACQ:STOP` (checked) and drops the pending sweep (device model §4.2); in continuous
  operation the next `acquire` starts a new one. Without `STOP` a running GUI would restart the sweep itself with the new settings (source `SettingsChanged`).
- **Read-back.** A write that sent a settings command ends with the 7 settings queries of the mode; an entry whose read-back differs from the request (`|a − b| ≤ 1e-6 + 1e-9·|a|`)
  is `coerced` with it. `changed` has every value that differs from the copy before the write. The settings sequence rises by one when the write sent a command for a
  `shapes_data` parameter or one of them changed. `schema_changed` is true after a mode switch and after a `s_parameters.select` change.
- `run("single_sweep")` sets `armed` and returns; any other action is `Error{Code::invalid_argument}`.

## 2d. acquire

`acquire` delivers one frame per sweep. With `continuous` true a new sweep starts as soon as the last frame is delivered; with `continuous` false a sweep starts when `armed`; with
neither it only polls the status (device model §4.5).

**Data path.** Single sweeps, polled: `X:ACQ:RUN` (checked), then `X:ACQ:FIN?` every 20 ms (the plugin's own loop, since `Scpi::poll` cannot interleave the progress queries of step 3; recorded: the first reply after `RUN` is `FALSE`, `TRUE` 5.3 s later at
2 MHz span, RBW 10 kHz), then one `X:TRAC:DATA? <trace>` per channel, then `DEV:STAT:ADCOVER?`. Choice against the GUI's streaming servers (guide: none; source
`streamingserver.cpp`, `preferences.h`): they send one JSON line per measured point (`pointNum`, `frequency`, `measurements`) on a separate TCP port per data type, are off by
default, are started by a preference, listen on every interface, and carry no sweep start or settings; the end of a sweep is a `pointNum` wrap, the settings of a point are unknown, and
the stream runs while the GUI sweeps continuously, where a trace read races the next sweep. Polling costs at most one 20 ms interval and about 4 ms of commands per frame (recorded
SCPI timings), so ≤ 10 % at sweeps of 0.2 s and above, which covers every recorded sweep; the streaming servers are for sweeps shorter than that, if a measurement shows the need (Q1), and
are not used by this step.

State: `pending` (start time, settings sequence, window and provenance at the start, the sweep's progress), `armed`, `last_status`, `estimate`. No command is sent while a reply is
awaited; every wait checks `stop_requested()` at least every 50 ms.

1. **Status.** Nothing pending and `status_interval` passed since `last_status`: `DEV:MODE?`, `DEV:STAT:UNLO?`, `DEV:STAT:UNLEV?`, `DEV:CONN?` and, in the network analyzer mode,
   `VNA:CAL:ACTIVE?` (a calibration loaded in an attached GUI is a `shapes_data` change). Values that differ from the copy go to
   `sink.changed(values, sequence)`. A mode other than the plugin's (the attach form's user changed it) is `sink.changed({mode})` and `sink.schema_changed()`; `DEV:CONN?` answering
   `Not connected` is `Error{Code::disconnected}` (the LibreVNA was unplugged).
2. **Start.** `continuous` or `armed`, nothing pending: write `X:ACQ:RUN`; record `time_start`, copy the window, sequence and provenance; clear `armed`. In the network analyzer
   mode the stimulus is on from here until the GUI stops after the last point.
3. **Wait.** Poll `X:ACQ:FIN?` every 20 ms. Every 250 ms read `X:ACQ:FREQ?` and `X:ACQ:AVGLEV?`: `report((AVGLEV + (f − start) / (stop − start)) / AVG, "sweeping")`, NaN in zero span. The
   server answers during a sweep, so no `busy_until`. A stall of `stall_limit` without the frequency moving, with `FIN?` still `FALSE`: write `X:ACQ:STOP`, `Error{Code::timeout}`, the
   sweep is dropped. The same query pair every 2 s also reads `DEV:CONN?`; `Not connected` is `Error{Code::disconnected}`.
4. **Read.** `FIN?` `TRUE`: `time` = now; for each channel `X:TRAC:DATA? <trace>` (query) and parse the points. A reply that is not a list of `[…]` tuples with 3 (VNA) or 2 (SA)
   numbers, or channels with different frequency lists, is `Error{Code::device_error}` naming the reply; the sweep is dropped. Then `DEV:STAT:ADCOVER?`.
5. **Deliver.** One `Frame`. Spectrum stream: one channel `trace[1]`, unit `dBm`, `x` a `Grid` from the first to the last frequency when the spacing is uniform (else the explicit
   list), `unit` `Hz`; 1001 points. `s_parameters` stream: channels `s11`, `s21` (and `s12`, `s22` with `full`), complex linear, `x` in Hz. `provenance` carries every
   `shapes_data` value; `settings_sequence` the sequence at the start; `overload` the ADC overload flag; `uncalibrated` true in the network analyzer mode when `VNA:CAL:ACTIVE?` was `None`
   at the start, from the copy of step 1 (false in the analyzer mode: the GUI applies no user calibration there). A zero-span window has `x` in `s`, a power sweep in `dBm` (the frame's axis follows what the
   GUI reports; Q11).
6. **Idle, pause, close.** `idle`: write `X:ACQ:STOP` (checked), the pending sweep is dropped and the stimulus is off. `pause`: return at once, the sweep stays pending and the GUI
   finishes it; the next call reads it. `close`: return at once; the destructor does the rest (§2b).

The estimate is the duration of the last sweep with the same settings sequence plus 20 %; before that sweep none (the progress of step 3 does not need it).

## 2e. Commands per open, per write and per frame

Round trips on local TCP take 0.02–1.6 ms, `DEV:LIST?` 27 ms and the connect 39 ms (§2, recorded), so the counts matter for a GUI on another machine and for the sweep rate only through the 20 ms poll.

| | Count |
| --- | --- |
| Per open, serial form, VNA mode (GUI at its defaults) | 31 queries (`*IDN?`, 2 × `SINGLE?`, 2 × `DEV:CONN?`, `DEV:LIST?`, the `*ESR?` after the connect, 11 `DEV:INF`, `DEV:MODE?`, 7 settings, `TRAC:LIST?`, 4 × `TRAC:PARAM?`), 8 checked commands (2 × `SINGLE TRUE`, 2 × `STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE`, 2 × `TRAC:DEL`), 2 unchecked writes (`*CLS`, `DEV:CONN <serial>`) |
| Per open, attach form, GUI already connected, VNA mode | 30 queries (the serial form's without `DEV:LIST?`, the second `DEV:CONN?` and the `*ESR?`, with `VNA:SWEEP?` and `VNA:SWEEPTYPE?`); the checked commands as the GUI's state needs (at least 4: 2 × `STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE`), no deletion, no `DEV:CONN <serial>` |
| Per write | 1 checked command per entry (the window is 2), `X:ACQ:STOP` first when it drops a sweep, then the 7 settings queries; a mode switch adds `STOP`, `DEV:MODE` and the new mode's settings and trace queries of open step 8 (3–7 and 3–5 queries) |
| Per frame (network analyzer, `forward`) | 1 checked command (`RUN`), one `FIN?` per 20 ms, 2 `TRAC:DATA?`, 1 `ADCOVER?`; every 250 ms 2 progress queries |
| Per frame (analyzer) | the same with 1 `TRAC:DATA?` |
| Per status poll | 4 queries every `status_interval`, 5 in the network analyzer mode (`VNA:CAL:ACTIVE?`) |

## 3. Quirks

- **The GUI starts sweeping by itself.** Every mode of the GUI is created running (source); with a connected device the first mode that is active sweeps at its settings. The
  private GUI's start sequence (§2b) stops them before the device connects, and the configuration keeps the levels at −40 dBm until then.
- **A second connection evicts the first.** The attach form takes the SCPI session of whoever used it, a script or the plugin of another RFBench server; discovery therefore never
  connects (§1).
- **Failed queries are silent.** An unknown command or a refused query prints nothing and sets bit 5 (§2); `DEV:MODE?` prints nothing when no mode is active.
- **`DEV:MODE` with an unknown mode prints the text `INVALID MDOE`** (source `appwindow.cpp`, sic) and sets no error bit. The plugin sends only `VNA` and `SA`.
- **`SINGLE TRUE` starts a sweep** when the GUI was not in single mode, and `X:ACQ:SINGLE TRUE` on a stopped GUI in single mode starts one too (source `SetSingleSweep`; the guide says it
  always does, the source starts one only when stopped). The plugin starts sweeps with `RUN`, which restarts a running sweep, and uses `SINGLE TRUE` only at open.
- **Settings written while stopped start nothing.** `SettingsChanged` returns when the mode is not running (source), so a write between sweeps takes effect at the next `RUN`.
- **`FIN?` in continuous mode** is `TRUE` for every sweep after the first and marks nothing; the plugin never leaves the GUI in continuous mode while it acquires.
- **Sweep times.** The analyzer's 1001-point sweep took 5.3 s at 2 MHz span with RBW 10 kHz and 4.9 s with RBW 100 kHz (recorded); wider spans and the network analyzer's sweeps are
  Q1. A DFT acquisition for low RBWs covers 96 points, at most 30 kHz, at a time (user manual, Spectrum Analyzer).
- **The analyzer has no attenuator, no preamp and no amplitude calibration.** The level range is about −110 to −10 dBm and the level accuracy is unspecified (manual: "the
  displayed signal level is not very accurate"); its detectors are `+PEAK` highest, `-PEAK` lowest, `SAMPLE` the middle measurement, `NORMAL` highest on odd and lowest on even points
  (Rosenfell), `AVERAGE` the mean of the measurements of a point (user manual, Spectrum Analyzer).
- **Port excitation.** The GUI excites a port when a trace needs it: `S11` and `S21` port 1, `S12` and `S22` port 2; with `Acquisition.alwaysExciteBothPorts` true every sweep excites both
  (source `ConfigureDevice`). The attach form keeps the GUI's setting; a user's GUI may have it true (the installed GUI's configuration does).
- **The stimulus level is one number for both ports.** The input level of any port should stay below −10 dBm for linear operation (user manual, Level).
- **Hardware version 1.** `DEV:INF:TEMP?` (`<source>/<LO1>/<CPU>` °C) and `MAN:*` exist only for it (guide); a later row.

## 4. Schema

P5r implements the rows marked P5r. Ids and tags are those of the other plugins for the same function (device model §5); the network analyzer's window, points, averaging and
`continuous` use the spectrum tags: they describe any swept window. The schema is the mode's: a mode switch is a schema change, so the generator mode has only the generator rows, the
analyzer mode the analyzer rows, and so on. "Command" columns use §2's short forms; "field" means the settings read of §2c. No groups.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (`SA`), `network_analyzer` (`VNA`), `generator` (`GEN`, not writable: locked) | rw | yes | `device.mode` | `DEV:MODE?` / `DEV:MODE` | P5r |
| `sweeping` | boolean | the acquisition of the mode runs; in the network analyzer mode the stimulus is on | r | no | | `X:ACQ:RUN?` | P5r |
| `firmware`, `hardware` | text | e.g. `1.6.5`, `1 Rev.B` | r | no | | `DEV:INF:FWREV?`, `DEV:INF:HWREV?` at open | P5r |
| `status.pll_unlocked`, `status.level_error` | boolean | | r | no | | `DEV:STAT:UNLO?`, `DEV:STAT:UNLEV?` | P5r |
| `status.adc_overload` | boolean | | r | no | | `DEV:STAT:ADCOVER?` (also the frame's `overload`) | P5r |
| `temperature.source`, `temperature.lo`, `temperature.cpu` | real, °C | hardware version 1 | r | no | | `DEV:INF:TEMP?` | later |
| `reference.input`, `reference.output` | choice | `internal`, `external`, `auto`; 0, 10, 100 MHz | rw | yes | | `DEV:REF:IN`, `DEV:REF:OUT` | later |
| **network analyzer** | | | | | | | |
| `sweep.start`, `sweep.stop` | real, Hz | `MINF` to `MAXF` (0–6 GHz on the bench unit) | rw | yes | `spectrum.start`, `spectrum.stop` | `VNA:FREQ:START?`, `STOP?` / window rule (§2c) | P5r |
| `sweep.center`, `sweep.span` | real, Hz | center within the range; span 0 to `MAXF − MINF` | rw | yes | `spectrum.center`, `spectrum.span` | derived from start and stop | P5r |
| `sweep.points` | integer | 2 to `MAXP` | rw | yes | `spectrum.points` | `VNA:ACQ:POINTS` | P5r |
| `if_bandwidth` | real, Hz, log scale | `MINIFBW` to `MAXIFBW` | rw | yes | `vna.if_bandwidth` | `VNA:ACQ:IFBW` | P5r |
| `trace[1].average_count` | integer | 1 and up; one count for every trace (the GUI has one) | rw | yes | `spectrum.average_count` | `VNA:ACQ:AVG` | P5r |
| `generator.level` | real, dBm | `MINPOW` to `min(MAXPOW, 0)` (−40 to 0 on the bench unit), coerced (§2a); the stimulus level, on during a sweep | rw | yes | `generator.level` | `VNA:STIM:LVL` | P5r |
| `s_parameters.select` | choice | `forward` (S11, S21), `full` (all four), `other` (attach form, read only) | rw (serial form) | yes | `vna.parameters` | trace table / `VNA:TRAC:NEW`, `PARAM`, `DEL` (§2c) | P5r |
| `calibration.active` | text | the active calibration type, `None` without | r | yes | `vna.calibration` | `VNA:CAL:ACTIVE?` | P5r |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` (§2d) | P5r |
| stream `s_parameters` | `s11`, `s21`, `s12`, `s22`: complex, linear, vs Hz | the traces of the GUI (§2b step 8) | | | | `X:ACQ:RUN`, `FIN?`, `TRAC:DATA?` | P5r |
| `dwell_time` | real, s | | rw | yes | | `VNA:ACQ:DWELL` | later |
| `sweep.spacing`, `sweep.type` | choice | `linear`, `log`; `frequency`, `power` (power sweep: `VNA:POW:START`, `STOP`, `VNA:STIM:FREQ`) | rw | yes | | `VNA:SWEEPTYPE`, `VNA:SWEEP` | later |
| `trace[n].mode` | choice | `clear_write`, `max_hold`, `min_hold` | rw | yes | `spectrum.trace_mode` | `VNA:TRAC:TYPE` | later |
| `calibration.load` | action, argument file | a calibration file the GUI wrote | | | | `VNA:CAL:LOAD?` | later |
| calibration with standards, de-embedding | | `VNA:CAL:*`, `VNA:DEEMB:*` (guide) | | | | | later (§5 Safety: LibreCAL) |
| **analyzer** | | | | | | | |
| `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` | real, Hz | `MINF` to `MAXF`; span 0 to `MAXF − MINF` | rw | yes | `spectrum.start`…`span` | `SA:FREQ:START?`, `STOP?` / window rule (§2c) | P5r |
| `sweep.points` | integer | `allowed` 1001 | rw | yes | `spectrum.points` | constant (recorded: 1001 points over 2 MHz) | P5r |
| `rbw` | real, Hz, log scale | `MINRBW` to `MAXRBW` (13–111500 Hz on the bench unit); no automatic RBW | rw | yes | `spectrum.rbw` | `SA:ACQ:RBW` | P5r |
| `detector` | choice | `peak` (`+PEAK`), `neg_peak` (`-PEAK`), `normal` (`NORMAL`), `sample` (`SAMPLE`), `average` (`AVERAGE`, `tag_value` `vendor:average`, Q9) | rw | yes | `spectrum.detector` | `SA:ACQ:DET` | P5r |
| `dft_window` | choice | `none`, `kaiser`, `hann`, `flattop` | rw | yes | | `SA:ACQ:WIND` | P5r |
| `trace[1].mode` | choice | `clear_write` (`OVERWRITE`), `max_hold` (`MAXHOLD`), `min_hold` (`MINHOLD`) | rw | yes | `spectrum.trace_mode` | `SA:TRAC:TYPE <PORT1 trace>` | P5r |
| `trace[1].average_count` | integer | 1 and up | rw | yes | `spectrum.average_count` | `SA:ACQ:AVG` | P5r |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` | P5r |
| stream `spectrum` | `trace[1]` in dBm vs Hz | the trace with parameter `PORT1` | | | | `SA:ACQ:RUN`, `FIN?`, `TRAC:DATA?` | P5r |
| `signal_id` | boolean | signal identification | rw | yes | | `SA:ACQ:SIGid` | later |
| `trace[2]` (`PORT2`) and its channel | | | | | | `SA:TRAC:*` | later |
| tracking generator: `generator.output`, `generator.level`, `generator.offset`, normalization | | | | | | `SA:TRACK:*` | later, locked |
| **generator** (locked) | | | | | | | |
| `generator.frequency`, `generator.level` | real, Hz; real, dBm | `MINF` to `MAXF`; `MINPOW` to `MAXPOW` | r | yes | `generator.frequency`, `generator.level` | `GEN:FREQ?`, `GEN:LVL?` | P5r |
| `generator.output` | boolean | always false: open and close write `GEN:PORT 0` | r | yes | `generator.output` | `GEN:PORT?` | P5r |
| generator writes | | frequency, level, then the output, never above the plugin's maximum; `mode` = `generator` | rw | yes | | `GEN:FREQ`, `GEN:LVL`, `GEN:PORT 1` | later, locked |

Not offered: `ref_level`, `display.range`, `attenuation`, `preamp`, `sweep_time`, `rbw.auto`, `unit.power` — the LibreVNA has none of them.

## 5. Safety and tests

### Safety ([bench rules](../development/hardware_bench.md))

- The bench path is port 1 → 3 dB attenuator → LibreSDR RX1A. The stimulus level of every test is −30 dBm or below, and the plugin's maximum is 0 dBm (§2a): the LibreSDR input sees at
  most −33 dBm in the tests (rule 1: at most −10 dBm). A test that writes a level writes −60 dBm (below the device's minimum, expected `coerced` to −40 dBm) or −30 dBm and lower; the
  coercion of a level above the maximum is a unit test on a recording, never a hardware test.
- Nothing transmits over the air: the plugin never enters the generator output or the tracking generator, and a hardware test cannot switch them on (the commands are on the never-send
  list). Port 2 transmits only for `S12` or `S22`: the private GUI keeps only `S11` and `S21` (§2b step 9, `Acquisition.alwaysExciteBothPorts=false`), and the hardware tests keep
  `forward`. What is on port 2 is not recorded in the bench document (Q4).
- Every output is off at the end of every test, also on failure: the fixture's teardown destroys the device (§2b close: `STOP`, `GEN:PORT 0`, `SA:TRACK:EN FALSE`, `DEV:DISC`, the GUI
  ends). A test that opens with the attach form starts its own GUI as a child process on a random port and stops it by PID (rule 7); it never attaches to a GUI it did not start.
- The LibreCAL (USB `1209:4122`, product `LibreCAL`) is never touched: the plugin opens no serial port and no USB device, and the headless GUI uses the LibreCAL only through a
  dialog that does not exist without a window (source: `LibreCALDialog` creates the device; no SCPI command references it). Calibration with the LibreCAL therefore cannot be driven
  through SCPI: it is done by a person in a GUI window, which saves a calibration file.
- **Calibration is not in step P5r.** The step reads the active type (`calibration.active`, the frame's `uncalibrated`) and delivers uncalibrated or GUI-calibrated data as the GUI has
  it. The next calibration step adds `calibration.load` (a file saved from the GUI) and, if wanted, the standards measurements (`VNA:CAL:ADD`, `MEASURE`, `ACTivate`) with a `prompt` per
  standard; the LibreCAL stays a GUI-window job.
- No firmware update (`DEV:UPDATE`), no factory reset (`*RST`), no `MAN:*`, no write to the device's stored configuration (the amplitude, receiver and source calibrations are
  written only by GUI dialogs). The private GUI's preferences go to its own folder, which is deleted.
- Every hardware test has a CTest `TIMEOUT` (below).

### Unit tests (suite `LibreVna`, `rfbench_ut_librevna`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/librevna/` with `src/` (`schema.cpp`, `address.cpp`, `gui_process.cpp`, `read_write.cpp`, `acquire.cpp`,
  `librevna_device.cpp`), `src/include/`, `src/include_private/`, `tests/ut_librevna.cpp`, `tests/hw_librevna.cpp`, `tests/data/`.
- **Recordings.** `tests/data/<HardwareTest>.jsonl` is a copy of the file the hardware test recorded; the GUI-start step is not in a recording (the stream starts at `*IDN?`). Allowed
  edits: `quiet` lines (each times out one read; a 50 ms slice consumes six, `doc/plugins/fsh.md` §5), the deletion of `FIN?` polls beyond two, a hand-written reply for what a
  hardware test must not provoke (a level above the maximum, `Not connected` after `DEV:CONN`, a stalled sweep, an `eof`).
- Tests:
  - `ALibreVnaLocatorParses…` (both forms, every refusal of §1), `ALibreVnaIdnIsRecognized`, `NoLibreVnaRecordingContainsAnUnlistedCommand`.
  - `ALibreVnaDiscoversUsbAndConfiguredAddresses` (no socket is opened, a configured serial form is not listed twice, no GUI installed lists nothing).
  - `ALibreVnaOpensIntoTheAnalyzerWithTheCommandsOfTheOpenClassification` (the exact command list of §2b, serial form and attach form, VNA and SA mode) and
    `ALibreVnaClosesWithOnlyUncheckedWritesAndRestoresTheAttachedGui` (the list of §2b close, closed during a pending sweep).
  - `ALibreVnaRefusesADeviceAnotherProgramHolds` (`busy`), `…AServerThatIsNoLibreVnaGui` (`unsupported`), `…AGuiWithoutTheTraceItNeeds`, `…AnEmptyDeviceList` (`disconnected`).
  - `ALibreVnaSweepsOnceInTheAnalyzerMode` (the first sweep of `LibreVnaSweepsTheAnalyzerOnce`: 1001 points, `x` the window, one `RUN`, `FIN?` until `TRUE`, one `TRAC:DATA?`) and
    `ALibreVnaSweepsOnceInTheNetworkAnalyzerMode` (channels `s11`, `s21`, complex, `uncalibrated`).
  - `ALibreVnaReportsTheValuesTheGuiClamped` (`coerced` with the read-back for window, IF bandwidth and RBW), `ALibreVnaCoercesAStimulusAboveItsMaximum` (+5 dBm: `coerced` to 0 dBm,
    nothing above 0 sent), `ALibreVnaCoercesAWindowWithStartAboveStop`.
  - `ALibreVnaSwitchesModesAndTheSchemaChanges` (analyzer → network analyzer → analyzer; `STOP` before each `DEV:MODE`; `schema_changed`), `ALibreVnaRejectsTheGeneratorMode`
    (`mode` = `generator` and a `generator.level` write are `rejected`, nothing sent), `ALibreVnaWritesBackTheTracesOfAnSParameterSet`.
  - `ALibreVnaDropsAPendingSweepOnAShapesDataWrite` (`STOP` first), `ALibreVnaReturnsOnPauseWithTheSweepPending`, `ALibreVnaStopsTheSweepOnIdle`, `ALibreVnaTimesOutAStalledSweep`,
    `ALibreVnaReportsAGuiThatEndedAsDisconnected` (`eof`), `ALibreVnaReportsAnUnpluggedLibreVnaAsDisconnected` (`Not connected` in the status poll).
  - `ALibreVnaPollsStatusAtItsInterval` (a mode change by the user is `changed` and `schema_changed`).
  - `TheLibreVnaModuleLoads` (`PluginLibrary::load`, then `discover`).

### Hardware tests (suite `LibreVnaHardware`, `rfbench_hw_librevna`)

- Label `hardware`, `TIMEOUT 180`; the runner test `hardware;hw_long` (two `gtest_discover_tests` calls as `plugins/tinysa/CMakeLists.txt`). Each test skips unless
  `RFBENCH_HARDWARE=1` and `discover` lists a `librevna:` address (the LibreVNA on USB and LibreVNA-GUI installed), with a message naming what is missing; recordings go to
  `$RFBENCH_RECORD_DIR/<test>.jsonl` when set. The address is the discovered serial form. No test needs the LibreSDR to run.
- **Standard network analyzer write**: `mode` `network_analyzer`, `sweep.start` 400 MHz, `sweep.stop` 500 MHz, `sweep.points` 101, `if_bandwidth` 10 kHz, `trace[1].average_count` 1,
  `generator.level` −30 dBm. **Standard analyzer write**: `sweep.center` 433.92 MHz, `sweep.span` 2 MHz, `rbw` 100 kHz, `detector` `peak`, `trace[1].average_count` 1. A write returns
  within 15 s, a read within 3 s.

| Test | Level | What it does and expects |
| --- | --- | --- |
| `ALibreVnaIsDiscoveredAndOpens` | 1 | `discover`: one entry for the serial; `Driver::open` returns; the label starts `LibreVNA `; `sweeping` false; `read({})` has every readable id; the status flags are readable; the open took < 15 s (Q6 logged) |
| `ALibreVnaSweepsTheAnalyzerOnce` | 1 | analyzer mode; standard analyzer write; `acquire` until one frame: 1001 finite levels, `x` equals the window, median below −80 dBm, `sweeping` false after `idle`; the duration is logged (Q1) |
| `ALibreVnaSweepsTheNetworkAnalyzerOnce` | 1 | standard network analyzer write; one frame: channels `s11` and `s21`, 101 finite complex points each, `x` equals the window, `uncalibrated` true, `generator.level` reads back −30 dBm; after `idle` `sweeping` is false; durations logged (Q1, Q2) |
| `ALibreVnaStopsTheStimulusAfterTheLastFrame` | 1 | the network analyzer sweeps in a `DeviceRunner` for 10 s; `unwatch`: `sweeping` reads false within 1 s; after `close` the GUI process the open started (its PID) is gone |
| `ALibreVnaReadsBackAndCoercesEverySetting` | 1 | one write per entry of both modes, each read back; IF bandwidth below its minimum, RBW 1 Hz, `sweep.points` 1 and the level −60 dBm are `coerced` to the limits the open read; window start above stop is `coerced` (§2c) |
| `ALibreVnaSwitchesModes` | 1 | analyzer → network analyzer → analyzer, each `schema_changed` with the new mode's ids; `mode` = `generator` is `rejected`; `GEN:PORT?` reads 0 |
| `ALibreVnaWritesBackTheS12AndS22Traces` | 1 | `s_parameters.select` `full`: four channels, one frame; `forward`: two (Q3, Q4); stimulus −30 dBm |
| `ALibreVnaCloseDuringASweepReturnsWithin200Ms` | 1 | analyzer, RBW 13 Hz at 2 MHz span (a long sweep), `acquire` on a thread; 2 s in, `close`: returns within 200 ms, the destructor within 200 ms (Q8) |
| `ALibreVnaAttachesToAGuiItStarted` | 1 | the test starts `LibreVNA-GUI --no-gui --port <free> --device <serial>` with its own `XDG_*` folder, with the private configuration of §2b, opens `librevna:127.0.0.1:<port>`: open does not delete traces; close puts back `SINGLE`, the sweep type and the mode; the test stops the GUI by PID |
| `ALibreVnaRunsInARunnerForSixtySeconds` (`hw_long`) | 1 | network analyzer, standard write, a `DeviceRunner`: ≥ 1 frame within 15 s; a `write` of `if_bandwidth` 20 kHz during acquisition delivers its values; at 30 s `continuous` false: no frame until 55 s; sequences non-decreasing |
| `ALibreVnaMeasuresTheCabledAttenuator` | 2: `RFBENCH_LIBREVNA_ATTENUATION_DB` | standard network analyzer write over 100–1000 MHz; the median of |S11| in dB is at most −2 × the attenuation + 3 dB (3 dB: −3 dB; Q10) and every point is finite |

### Recordings to make

`ALibreVnaIsDiscoveredAndOpens` (open and close), `ALibreVnaSweepsTheAnalyzerOnce`, `ALibreVnaSweepsTheNetworkAnalyzerOnce`, `ALibreVnaWritesBackTheS12AndS22Traces`,
`ALibreVnaSwitchesModes`, `ALibreVnaAttachesToAGuiItStarted` (the attach-form open and close).

## 6. Open questions

Not settled without the LibreVNA. Each is measured by the hardware test named and written into the place named before the code relies on it.

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| Q1 | Network analyzer sweep time against points and IF bandwidth (101 points at 10 kHz, 501 at 1 kHz, 1001 at 100 Hz); analyzer sweep time against span and RBW beyond the recorded 2 MHz; whether the 20 ms poll loses more than 10 % at any usable setting (if so, the streaming servers) | `ALibreVnaSweepsTheNetworkAnalyzerOnce`, `…TheAnalyzerOnce` | §2d, §3 |
| Q2 | After `VNA:ACQ:RUN`, `VNA:ACQ:FIN?` is `FALSE` at once and `X:TRAC:DATA?` after `TRUE` holds the new sweep (recorded for the analyzer only); the GUI stops by itself after the last point in the network analyzer mode and the plugin's `RUN` for the next frame is not undone by that late stop | same | §2d |
| Q3 | A fresh private GUI has the traces `S11`, `S12`, `S21`, `S22` and `Port1`, `Port2` (guide examples); `VNA:TRAC:PARAM?`, `VNA:TRAC:DEL`, `VNA:TRAC:NEW`, `VNA:TRAC:PARAM <t> <p>` are accepted with the replies §2 assumes; the `X:TRAC:DATA? <S11>` tuple is `[Hz,re,im]` | `ALibreVnaWritesBackTheS12AndS22Traces` | §2, §2b |
| Q4 | With only `S11` and `S21` and `Acquisition.alwaysExciteBothPorts=false` port 2 is not excited, and with `S12` it is (needs a receiver on port 2); what is cabled on port 2 | `ALibreVnaWritesBackTheS12AndS22Traces` with a receiver on port 2 | §3, §5, hardware_bench.md |
| Q5 | `DEV:CONN` and `DEV:MODE VNA` with `X:ACQ:STOP` sent first start no stimulus (the LibreSDR sees no tone on RX1A before the first `RUN`); the private configuration's keys are honored (`Startup.ConnectToFirstDevice` is, recorded; `Acquisition.alwaysExciteBothPorts` and the two levels are not) | `ALibreVnaIsDiscoveredAndOpens` with the LibreSDR | §2b |
| Q6 | The GUI's start time (the 10 s limit is a bound, not a measurement), and what `DEV:CONN` does when another program holds the LibreVNA: the answer of `DEV:CONN?`, a hang, or a GUI-side dialog | `ALibreVnaIsDiscoveredAndOpens`, with a second GUI holding the device | §2b |
| Q7 | The GUI listens on every interface (source); `ss -ltn` of the private GUI shows `0.0.0.0:<port>` | `ALibreVnaIsDiscoveredAndOpens` | §1 |
| Q8 | The GUI ends within 100 ms of SIGTERM and the LibreVNA is idle after `STOP`, `DEV:DISC` and the kill; `close` during a sweep returns within 200 ms | `ALibreVnaCloseDuringASweepReturnsWithin200Ms` | §2b |
| Q9 | The `AVERAGE` detector's mean is of power or of voltage (the manual says "average"); the `NORMAL` detector is Rosenfell | analyzer against a CW tone from the LibreSDR | §4 |
| Q10 | |S11| of port 1 → 3 dB → LibreSDR RX1A, uncalibrated: its level and the bound of `ALibreVnaMeasuresTheCabledAttenuator` | same | §5 |
| Q11 | The x axis of a zero-span and a power sweep, and `FREQ?`/`TIME?`/`POW?` during them | a test with `sweep.span` 0 | §2d |
| Q12 | `START` then `STOP` yields the written window in both modes, including a start above the old stop and a stop below the old start (the analyzer's recorded sequence is `CENT`, `SPAN`, `CENT`) | `ALibreVnaReadsBackAndCoercesEverySetting` | §2c |
| Q13 | The values the GUI clamps: `VNA:STIM:LVL -60` reads back −40, IF bandwidth and points; `VNA:ACQ:POINTS` above `MAXP` (the GUI allows 65535 with `Acquisition.allowSegmentedSweep`); the limits `MINIFBW`, `MAXIFBW`, `MAXP` of the bench unit | same | §2a, §4 |
| Q14 | The strings `VNA:CAL:ACTIVE?` returns (`None` without a calibration, source) | a recording with a calibration loaded in a GUI window | §4 |
| Q15 | `DEV:STAT:ADCOVER?` is latched or live, and when the GUI clears it | `ALibreVnaSweepsTheNetworkAnalyzerOnce` | §2d |
| Q16 | What the GUI does when the LibreVNA is unplugged during a sweep: `DEV:CONN?` answers `Not connected`, `FIN?` stays `FALSE` | a unit test on a hand-written recording, then an unplug | §2d |
| Q17 | `X:ACQ:FREQ?` is valid during a sweep (guide) and does not move while the sweep stalls | `ALibreVnaSweepsTheAnalyzerOnce` | §2d |
| Q18 | Whether `VNA:ACQ:AVGLEV?` counts completed sweeps (guide's table) so the progress of §2d is monotone | `ALibreVnaSweepsTheNetworkAnalyzerOnce` with 4 averages | §2d |
