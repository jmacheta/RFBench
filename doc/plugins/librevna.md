# Plugin `librevna`: LibreVNA through LibreVNA-GUI

Step P5r implements the spectrum analyzer mode with its tracking generator, the network analyzer (VNA) mode, the generator mode and the device status; calibration and the
normalization of the tracking generator come later (§4). The LibreVNA has no command interface of its own. The plugin drives the SCPI server of LibreVNA-GUI v1.6.5, which it starts
headless or finds already running. The plugin gives full control of the device: levels are coerced only to the device's own limits, and only the commands that would reset the
device, update its firmware or write its stored configuration are never sent (§2).
Facts marked "guide" come from the LibreVNA SCPI Programming Guide of LibreVNA-GUI v1.6.5 (`Documentation/UserManual/ProgrammingGuide.tex`), "source" from the GUI's source of the same
version (`Software/PC_Application/LibreVNA-GUI/`), "recorded" from sessions recorded on the bench unit. What only a bench measurement can settle is listed in §6 (Q1–Q19) and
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
  −40 to 0 dBm, RBW 13–111500 Hz (recorded). The LibreVNA is on the USB bus (1209:4121, as of 2026-12-12). On the bench port 1 goes through a 3 dB attenuator to LibreSDR RX1A and port 2 has
  an antenna that the owner allows to transmit ([bench](../development/hardware_bench.md)).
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

- `transport::Scpi` with `ScpiDialect{"\n", "*ESR?", ScpiErrors::event_status, 5 s, abort_grace 50 ms}`. The GUI has no error queue: it sets bit 5 (command error) of the event status register
  for an unknown command, a refused parameter or a failed query, and bit 4 (execution error) for a refused action; `*ESR?` returns the register and clears it (guide; source
  `scpi.cpp`). `Scpi::command` writes a command, then reads `*ESR?`; a non-zero value other than bit 0 is `Error{Code::device_error}`. A query that fails gets **no reply**
  (source `scpi.cpp`: the failing result is not printed); `Scpi::query` then reads `*ESR?` and returns `Code::device_error` instead of waiting out the timeout.
  `Scpi::query` discards unread input before it writes. A call that is aborted after its write waits up to `abort_grace` (50 ms) for the reply and drops it, so the reply of an abandoned `X:ACQ:FIN?` never answers the `*ESR?` of the next command (the GUI answers late while it sweeps).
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
| `DEV:STA:ADCOVER?`, `DEV:STA:UNLO?`, `DEV:STA:UNLEV?` | `TRUE`/`FALSE`: ADC overload, PLL unlocked, output level error (recorded; `STA` is the short form of `STAtus`, `STAT` is a command error) |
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
| `SA:TRACK:EN <b>`, `SA:TRACK:LVL <dBm>`, `SA:TRACK:OFF <Hz>`, `SA:TRACK:PORT <1\|2>` and their `?` | the tracking generator of the analyzer: output, level, frequency offset from the sweep, port (recorded: `FALSE`, `-20`, `0`, `1` in a fresh GUI) |
| `GEN:FREQ <Hz>`, `GEN:LVL <dBm>`, `GEN:PORT <0\|1\|2>` and their `?` | the generator: frequency, level, output port; port 0 is the output off (recorded `1e+09`, `-40`) |

The guide's heading `SA:ACQuisition:RBW` gives the syntax `SA:ACQuisition:IFBW`; the GUI takes `RBW` (recorded, `SA:ACQ:RBW 10000` accepted).

**Never send:** `*RST` (resets the GUI and the connected device to defaults); `DEV:UPDATE` (firmware update); `MAN:*` (manual hardware control: every hardware component);
`DEV:SETUP:*`, `VNA:CAL:SAVE`, `VNA:CAL:LOAD?`, `VNA:CAL:KIT:*` (they read and write files on the GUI's machine), `DEV:PREF`, `DEV:APPLYPREF` (GUI preferences) and so every write to the
stored configuration. `is_never_sent` implements the list as a prefix test on the command in either spelling, every command passes it before it is written, and the unit test
`TheNeverSendListIsRefusedInEverySpelling` and `EveryCommandThePluginSendsPassesTheGuard` check it; a match is `Error{Code::device_error}` (`refusing to send '<command>': it is on the never-send list`) and nothing is written. The generator, the tracking generator and the stimulus are not on
the list: the plugin never limits a level or an output beyond the device's own limits. Not sent in this step only because nothing needs them: `DEV:REF:IN`, `DEV:REF:OUT`,
`VNA:CAL:RESET`, `ADD`, `MEASURE`, `ACTivate`, `VNA:DEEMB:*`, `SA:TRACK:NORM:*`. The plugin never opens a serial port and never speaks to the LibreCAL (§5 Safety).

## 2a. Limits

Read at open: `DEV:INF:LIM:*` of §2. The plugin enforces no limit of its own. The GUI clamps the VNA, SA and IF values to the device's limits without an error, so the plugin sends
the number, reads it back and reports `coerced` (device model §4.2). Levels (the stimulus, the tracking generator, the generator) are coerced to `MINPOW`..`MAXPOW` before they are
sent; the bench unit's range is −40 to 0 dBm (recorded).

## 2b. Open and close

`Driver::open` parses the address and calls `Result<std::unique_ptr<device::Device>> open_librevna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess>
gui, device::Host &host, device::Progress &progress, LibreVnaOptions options = {})`, with `struct LibreVnaOptions { std::chrono::milliseconds status_interval{10000}, stall_limit{60000}, start_limit{2500};
std::filesystem::path private_folder; std::string serial; }` (the serial and folder of a started GUI). The serial form first starts the GUI (below); the attach form connects
`TcpSocket::connect(host, port, 3 s)`. Every wait of open checks `progress.stop_requested()`, and an open that fails stops the GUI it started.

**Open and close do not modify the state of anything the plugin did not start.** Open only reads, apart from the session itself (the connect of a private GUI); close ends the plugin's own session. What an
operation needs is sent inside that operation (the single sweep mode and `RUN` in `acquire`, the trace commands in the `s_parameters.select` write, `STOP` in the write that drops a
sweep).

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
configuration auto-connects at start and holds other sweep settings); `Startup.ConnectToFirstDevice=false` makes the GUI start unconnected (recorded: the first reply is `Not
connected`); `Acquisition.alwaysExciteBothPorts=false` limits the stimulus to the ports the traces need (the default is `true`; source `preferences.h`); the sweep level of a fresh GUI is
−40 dBm; `--device` lets the GUI see no other LibreVNA. It then retries `TcpSocket::connect` every 100 ms for at most 10 s: the process ending first is `Error{Code::device_error}`
(`the GUI ended before its SCPI server started`), the limit `Error{Code::timeout}`. The folder and the process go with the device. The start takes about 0.1 s (recorded: open
0.15–0.17 s in all, Q6).

Sequence (each a checked `Scpi::command` unless noted; a failed query or a checked command with an error bit fails open with `Error{Code::device_error}` carrying the `Scpi` message):

1. `*IDN?` (query). Not `is_librevna_idn`: `Error{Code::unsupported}`, message `this is no LibreVNA-GUI: it answers '<reply>' to *IDN?`; nothing more is sent.
2. `*CLS` (`Scpi::write`): a stale bit of another client would fail the first checked command.
3. Found state, kept for the plugin's copy: `VNA:ACQ:SINGLE?`, `SA:ACQ:SINGLE?`, `DEV:CONN?` (queries), and in the attach form `VNA:SWEEP?`, `VNA:SWEEPTYPE?`.
4. Connect: open first waits `connect_delay` (500 ms), so a disconnect of a session that just ended, in any process, has settled (Q19). `DEV:CONN?` answered a serial (a GUI that is connected): nothing more. `Not connected`: `DEV:LIST?`; the serial form needs its serial in the list, else `Error{Code::disconnected}`,
   message `no LibreVNA <serial> on USB: LibreVNA-GUI lists '<list>'`; the attach form takes the first entry, an empty list is the same error. `DEV:CONN <serial>` (`Scpi::write`),
   `DEV:CONN?` (query), then `Scpi::check_errors`. An answer other than the serial is `Error{Code::busy}`, message `LibreVNA-GUI cannot connect the LibreVNA <serial>, which another
   program may use: it answers '<reply>'`. The plugin's own connect is the one thing open writes, and close ends it.
5. Identity and limits: `DEV:INF:FWREV?`, `DEV:INF:HWREV?`, the nine `DEV:INF:LIM:*` queries of §2. `Schema::device_label` is `LibreVNA <hardware> (firmware <fw>, GUI <version>)`, e.g.
   `LibreVNA 1 Rev.B (firmware 1.6.5, GUI 1.6.5)`; the GUI version is the last field of `*IDN?`.
6. `DEV:MODE?` (query). `VNA` is `network_analyzer`, `SA` is `analyzer`, `GEN` is `generator`; open does not switch the mode. A freshly connected GUI answers `VNA` (recorded).
7. The traces of that mode: `X:TRAC:LIST?` and `X:TRAC:PARAM? <trace>` for each name; then its settings (queries, §2c); then `VNA:ACQ:RUN?` for `sweeping`. A mode's trace table is read
   again when the plugin enters the mode. The VNA channels are the traces whose parameter is `S11`, `S21`, `S12`, `S22` (a fresh GUI has exactly these four; recorded); the SA channel
   is the trace with parameter `PORT1`. A mode without the trace it needs makes open fail with `Error{Code::unsupported}`, message `the GUI has no <S11|PORT1> trace`.

Open deletes no trace, switches nothing off and sets no setting. After open: nothing pending, `continuous` true, settings sequence 1. A GUI starts every mode running, so a fresh private
GUI is sweeping the network analyzer with its stimulus at −40 dBm when open returns (recorded: `VNA:ACQ:RUN?` is `TRUE`); `sweeping` says so, and the plugin leaves it to the first write
or `acquire` (§2c, §2d) to change it. The settings of the mode are what the GUI held; a fresh GUI holds sweep 1 MHz–6 GHz, 501 points, IF bandwidth 1 kHz, stimulus −40 dBm, and in
the analyzer 950–1050 MHz, RBW 10 kHz, `KAISER`, `+PEAK` (recorded).

**Open classification** (device model §4.1). Reads: everything in the sequence except the connect. The connect belongs to the plugin's own session and is undone by close. The private
folder and the GUI process are the plugin's own. No state of the device is changed by open or close.

**Close.** The `Device` destructor reads nothing and checks nothing. In the serial form it writes (`Scpi::write`, failures ignored) `DEV:DISC` when open connected the LibreVNA, waits for the reply to `*ESR?` so the GUI has handled it, runs `ChildProcess::stop(100 ms)` (SIGTERM, then kill) and removes the folder. In the attach form (a user's GUI) it writes only `DEV:DISC` when open connected the LibreVNA: the GUI, its sweep and everything the user had stay. It returns within 200 ms, also during a sweep (the destructor took 11 ms with a sweep running; Q8).

## 2c. Read, write, run

- `read(ids)` queries the device. The settings of the mode (open step 7) are queried each time: VNA 7 (`VNA:FREQ:START?`, `VNA:FREQ:STOP?`, `VNA:ACQ:POINTS?`, `VNA:ACQ:IFBW?`,
  `VNA:ACQ:AVG?`, `VNA:STIM:LVL?`, `VNA:CAL:ACTIVE?`); SA 11 (`SA:FREQ:START?`, `SA:FREQ:STOP?`, `SA:ACQ:RBW?`, `SA:ACQ:WIND?`, `SA:ACQ:DET?`, `SA:ACQ:AVG?`, `SA:TRAC:TYPE? <trace>`,
  `SA:TRACK:EN?`, `SA:TRACK:LVL?`, `SA:TRACK:OFF?`, `SA:TRACK:PORT?`); generator 3 (`GEN:FREQ?`, `GEN:LVL?`, `GEN:PORT?`). `DEV:MODE?` for `mode`, `X:ACQ:RUN?` for `sweeping`, the three
  `DEV:STA:*` queries for the status; `continuous`, the firmware, the hardware and the limits come from the plugin's copy. `read({})` and a read of every id also re-read the trace
  tables. A pending sweep stays pending.
- `write` applies the entries in the order below; results are in request order. An entry is `rejected` with a message naming the id and the reason when its id is unknown or
  read-only, its value has the wrong type, is not finite or is outside its choices, it is `sweep.points` other than 1001 in the analyzer mode, or it belongs to another mode than the
  current one's (`the LibreVNA is in the analyzer mode`; a `mode` entry in the same write counts, so a write may switch the mode and write the new mode's settings). A refused command makes
  its entries `rejected` with the `Scpi::command` message. A number outside its range is `coerced` (device model §4.2): to the limits of §2a, which the GUI would clamp to as well.
- Order: (1) `mode`; (2) `s_parameters.select`; (3) the window; (4) `sweep.points`; (5) `rbw`; (6) `if_bandwidth`; (7) `detector`, `dft_window`; (8) `trace[1].mode`;
  (9) `trace[1].average_count`; (10) `generator.frequency`, `generator.level`, `generator.offset`, `generator.port`, `generator.output` (the output last, on the port chosen
  before it); (11) `continuous`: copy.
- **Mode.** `DEV:MODE <m>` (`VNA`, `SA`, `GEN`), then `X:ACQ:STOP` of the mode entered (every mode starts running; the generator has none). A running acquisition of the mode left is
  stopped first, as every write that changes a `shapes_data` value does. The schema changes (device model §7): the entry is `applied`, `schema_changed` true, and the write reads the
  new mode's settings and traces (open step 7). The mode switch idles the device.
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on (start, stop) of the last settings read: `start` keeps the stop, `stop` keeps the start,
  `center` keeps the span, `span` keeps the center. The result is one `X:FREQ:START <s>` and one `X:FREQ:STOP <e>`, in that order whatever the request: the GUI moves the stop up to a
  start above it, so `START` then `STOP` gives (s, e) for every s ≤ e (source `SetStartFreq`, `SetStopFreq`; Q12). A window the entries invert is `coerced` as device model §4.2 says:
  the written edge wins and the other edge moves onto it (the GUI's own rule; the smallest span is 0, zero span), and the entries are `coerced` with the window the GUI holds; a
  negative `sweep.span` rejects every window entry. A start or stop outside `MINF`..`MAXF` is `coerced` to it. Values are rounded to 1 Hz.
- **s_parameters.select** (network analyzer mode): `forward` has traces `S11` and `S21`, `full` also `S12` and `S22`. A change deletes the traces the new set does not
  have (`VNA:TRAC:DEL`) and creates the ones it needs (`VNA:TRAC:NEW <name>`, `VNA:TRAC:PARAM <name> <S12|S22>`, names `S12`, `S22`); the stream's channel set follows, a schema
  change. The value read is `forward` when the GUI has `S11` and `S21` and no `S12` or `S22`, `full` when it has all four, `other` otherwise; `other` cannot be written. The traces belong to the GUI, so in the attach form the write changes the user's traces. Which ports transmit follows the traces (§3); the owner allows port 2 to transmit.
- **Pending sweep.** A write with an entry of a `shapes_data` parameter first sends `X:ACQ:STOP` (checked) and drops the pending sweep (device model §4.2); in continuous
  operation the next `acquire` starts a new one. Without `STOP` a running GUI would restart the sweep itself with the new settings (source `SettingsChanged`).
- **Generator and tracking generator.** In the analyzer mode `generator.output`, `generator.level`, `generator.offset` and `generator.port` drive the tracking generator (`SA:TRACK:EN`, `LVL`,
  `OFF`, `PORT`); in the generator mode `generator.frequency`, `generator.level`, `generator.port` and `generator.output` drive the generator (`GEN:FREQ`, `LVL`, `PORT`). The GUI has
  one command for the generator's output and port, `GEN:PORT <0|1|2>`: `generator.output` false is `GEN:PORT 0`, true is `GEN:PORT <port>`, and a `generator.port` write while the output is
  off only keeps the port for the next switch on. In the network analyzer mode `generator.level` is the stimulus level. Levels are coerced to `MINPOW`..`MAXPOW`.
- **Read-back.** A write that sent a settings command ends with the settings queries of the mode; an entry whose read-back differs from the request (`|a − b| ≤ 1e-6 + 1e-9·|a|`)
  is `coerced` with it. `changed` has every value that differs from the copy before the write. The settings sequence rises by one when the write sent a command for a
  `shapes_data` parameter or one of them changed. `schema_changed` is true after a mode switch and after a `s_parameters.select` change.
- `run("single_sweep")` sets `armed` and returns; any other action is `Error{Code::invalid_argument}`.

## 2d. acquire

`acquire` delivers one frame per sweep. With `continuous` true a new sweep starts as soon as the last frame is delivered; with `continuous` false a sweep starts when `armed`; with
neither it only polls the status (device model §4.5).

**Data path.** Single sweeps, polled: the first sweep of a session starts with `X:ACQ:STOP` (the GUI may have run since before the session, and a sweep started on top of that run sometimes never starts, Q19); when the GUI is not in single sweep mode `X:ACQ:SINGLE TRUE` (checked; in the network analyzer mode also `VNA:SWEEP FREQUENCY` and `VNA:SWEEPTYPE LIN` when the GUI holds others), then `X:ACQ:RUN` (checked), then `X:ACQ:FIN?` every 20 ms (the plugin's own loop, since `Scpi::poll` cannot interleave the progress queries of step 3; recorded: the first reply after `RUN` is `FALSE`, `TRUE` 5.3 s later at
2 MHz span, RBW 10 kHz; 0.77 s for 101 points at 10 kHz IF bandwidth), then one `X:TRAC:DATA? <trace>` per channel, then `DEV:STA:ADCOVER?`. Choice against the GUI's streaming servers (guide: none; source
`streamingserver.cpp`, `preferences.h`): they send one JSON line per measured point (`pointNum`, `frequency`, `measurements`) on a separate TCP port per data type, are off by
default, are started by a preference, listen on every interface, and carry no sweep start or settings; the end of a sweep is a `pointNum` wrap, the settings of a point are unknown, and
the stream runs while the GUI sweeps continuously, where a trace read races the next sweep. Polling costs at most one 20 ms interval and about 4 ms of commands per frame (recorded
SCPI timings), so ≤ 10 % at sweeps of 0.2 s and above, which covers every recorded sweep; the streaming servers are for sweeps shorter than that, if a measurement shows the need (Q1), and
are not used by this step.

State: `pending` (start time, settings sequence, window and provenance at the start, the sweep's progress), `armed`, `last_status`. No command is sent while a reply is
awaited; every wait checks `stop_requested()` at least every 50 ms.

1. **Status.** Nothing pending and `status_interval` passed since `last_status`: `DEV:MODE?`, `DEV:STA:UNLO?`, `DEV:STA:UNLEV?`, `DEV:CONN?` and, in the network analyzer mode,
   `VNA:CAL:ACTIVE?` (a calibration loaded in an attached GUI is a `shapes_data` change). Values that differ from the copy go to
   `sink.changed(values, sequence)`. A mode other than the plugin's (the attach form's user changed it) is `sink.changed({mode})` and `sink.schema_changed()`; `DEV:CONN?` answering
   `Not connected` is `Error{Code::disconnected}` (the LibreVNA was unplugged).
2. **Start.** `continuous` or `armed`, nothing pending: write `X:ACQ:STOP` when it is the session's first sweep, the single sweep mode when the GUI is not in it, then `X:ACQ:RUN`; record `time_start`, copy the window, sequence and provenance; clear `armed`. In the network analyzer
   mode the stimulus is on from here until the GUI stops after the last point.
3. **Wait.** Poll `X:ACQ:FIN?` every 20 ms. Every 250 ms read `X:ACQ:FREQ?` and `X:ACQ:AVGLEV?`: `report((AVGLEV + (f − start) / (stop − start)) / AVG, "sweeping")`, NaN in zero span. The
   server answers during a sweep, so no `busy_until`. A sweep whose `X:ACQ:FREQ?` still reads 0 `start_limit` after the start (2.5 s, three times the longest healthy start measured, 0.8 s) is stopped and started once more (`X:ACQ:STOP`, `X:ACQ:RUN`, once per sweep). A stall of `stall_limit` without the frequency moving, with `FIN?` still `FALSE`: write `X:ACQ:STOP`, `Error{Code::timeout}`, the
   sweep is dropped. The same query pair every 2 s also reads `DEV:CONN?`; `Not connected` is `Error{Code::disconnected}`.
4. **Read.** `FIN?` `TRUE`: `time` = now; for each channel `X:TRAC:DATA? <trace>` (query) and parse the points. A reply that is not a list of `[…]` tuples with 3 (VNA) or 2 (SA)
   numbers, or channels with different frequency lists, is `Error{Code::device_error}` naming the reply; the sweep is dropped. Then `DEV:STA:ADCOVER?`.
5. **Deliver.** One `Frame`. Spectrum stream: one channel `trace[1]`, unit `dBm`, `x` a `Grid` from the first to the last frequency when the spacing is uniform (else the explicit
   list), `unit` `Hz`; 1001 points. `s_parameters` stream: channels `s11`, `s21` (and `s12`, `s22` with `full`), complex linear, `x` in Hz. `provenance` carries every
   `shapes_data` value; `settings_sequence` the sequence at the start; `overload` the ADC overload flag; `uncalibrated` true in the network analyzer mode when `VNA:CAL:ACTIVE?` was `None`
   at the start, from the copy of step 1 (false in the analyzer mode: the GUI applies no user calibration there). A zero-span window has `x` in `s`, a power sweep in `dBm` (the frame's axis follows what the
   GUI reports; Q11). The device model §6 defines zero span as the level at the center against time (`Grid{0, sweep_time, count}` in `s`); what the GUI reports at span 0 is open (Q11), and delivering the
   definition goes with Q4 (the native USB driver), not now — today the plugin maps a zero-span window onto `x` in `s` with the GUI's per-point frequencies and nothing more.
6. **Idle, pause, close.** `idle`: write `X:ACQ:STOP` (checked), the pending sweep is dropped and the stimulus is off (only when a sweep is pending or the GUI runs). `pause`: return at once, the sweep stays pending and the GUI
   finishes it; the next call reads it. `close`: return at once; the destructor ends the session (§2b).

## 2e. Commands per open, per write and per frame

Round trips on local TCP take 0.02–1.6 ms, `DEV:LIST?` 27 ms and the connect 39 ms (§2, recorded), so the counts matter for a GUI on another machine and for the sweep rate only through the 20 ms poll.

| | Count |
| --- | --- |
| Per open, serial form (a GUI without a connection) | 31 queries (`*IDN?`, 2 × `SINGLE?`, 2 × `DEV:CONN?`, `DEV:LIST?`, the `*ESR?` after the connect, 11 `DEV:INF`, `DEV:MODE?`, `TRAC:LIST?` and 4 × `TRAC:PARAM?`, 7 settings, `ACQ:RUN?`), no checked command, 2 unchecked writes (`*CLS`, `DEV:CONN <serial>`) |
| Per open, attach form, GUI already connected | the same queries without `DEV:LIST?`, the second `DEV:CONN?` and the `*ESR?`, with `VNA:SWEEP?` and `VNA:SWEEPTYPE?`; no write but `*CLS` |
| Per write | 1 checked command per entry (the window is 2), `X:ACQ:STOP` first when it drops a sweep, then the settings queries of the mode (7, 11 or 3); a mode switch adds `DEV:MODE`, `STOP` and the new mode's settings and trace queries of open step 7 |
| Per frame (network analyzer, `forward`) | 1 checked command (`RUN`; the first frame of a session adds `STOP` and `SINGLE TRUE`, a sweep that did not start adds `STOP` and `RUN` once), one `FIN?` per 20 ms, 2 `TRAC:DATA?`, 1 `ADCOVER?`; every 250 ms 2 progress queries |
| Per frame (analyzer) | the same with 1 `TRAC:DATA?` |
| Per status poll | 4 queries every `status_interval`, 5 in the network analyzer mode (`VNA:CAL:ACTIVE?`) |

## 3. Quirks

- **The GUI starts sweeping by itself.** Every mode of the GUI is created running (source); with a connected device the first mode that is active sweeps at its settings (recorded: the
  network analyzer runs right after `DEV:CONN`). The plugin does not stop it at open; the private configuration keeps the levels of a fresh GUI at −40 dBm.
- **`STA`, not `STAT`.** The status commands are `DEV:STA:UNLO?`, `DEV:STA:UNLEV?`, `DEV:STA:ADCOVER?` (recorded: `DEV:STAT:UNLO?` is a command error). The long forms `DEVICE:STATUS:UNLOCKED?` work too.
- **A sweep may never start (Q19).** A LibreVNA that a GUI connects less than about 0.3 s after the previous GUI disconnected streams without ever starting the sweep it is asked for: `X:ACQ:FREQ?` stays 0 and `FIN?` `FALSE` for good, in both modes (recorded). Open waits 500 ms before its connect (`LibreVnaOptions::connect_delay`), whatever process disconnected last; `acquire` starts the first sweep of a session from `STOP` and restarts a sweep that shows no start once (§2d), which covers a device left running by a crashed GUI; it reports `Error{Code::timeout}` after `stall_limit` otherwise.
- **A second connection evicts the first.** The attach form takes the SCPI session of whoever used it, a script or the plugin of another RFBench server; discovery therefore never
  connects (§1).
- **Failed queries are silent.** An unknown command or a refused query prints nothing and sets bit 5 (§2); `DEV:MODE?` prints nothing when no mode is active.
- **`DEV:MODE` with an unknown mode prints the text `INVALID MDOE`** (source `appwindow.cpp`, sic) and sets no error bit. The plugin sends only `VNA` and `SA`.
- **`SINGLE TRUE` starts a sweep** when the GUI was not in single mode, and `X:ACQ:SINGLE TRUE` on a stopped GUI in single mode starts one too (source `SetSingleSweep`; the guide says it
  always does, the source starts one only when stopped). The plugin starts sweeps with `RUN`, which restarts a running sweep, and sets the single sweep mode in the first `acquire` that needs it.
- **Settings written while stopped start nothing.** `SettingsChanged` returns when the mode is not running (source), so a write between sweeps takes effect at the next `RUN`.
- **`FIN?` in continuous mode** is `TRUE` for every sweep after the first and marks nothing; the plugin never leaves the GUI in continuous mode while it acquires.
- **Sweep times.** The analyzer's 1001-point sweep took 5.3 s at 2 MHz span with RBW 10 kHz and 4.9 s with RBW 100 kHz (recorded); wider spans and the network analyzer's sweeps are
  Q1. A DFT acquisition for low RBWs covers 96 points, at most 30 kHz, at a time (user manual, Spectrum Analyzer).
- **The analyzer has no attenuator, no preamp and no amplitude calibration.** The level range is about −110 to −10 dBm and the level accuracy is unspecified (manual: "the
  displayed signal level is not very accurate"); its detectors are `+PEAK` highest, `-PEAK` lowest, `SAMPLE` the middle measurement, `NORMAL` highest on odd and lowest on even points
  (Rosenfell), `AVERAGE` the mean of the measurements of a point (user manual, Spectrum Analyzer).
- **Port excitation.** The GUI excites a port when a trace needs it: `S11` and `S21` port 1, `S12` and `S22` port 2; with `Acquisition.alwaysExciteBothPorts` true every sweep excites both
  (source `ConfigureDevice`). The private GUI has it false; a user's GUI may have it true (the installed GUI's configuration does).
- **The stimulus level is one number for both ports.** The input level of any port should stay below −10 dBm for linear operation (user manual, Level).
- **Hardware version 1.** `DEV:INF:TEMP?` (`<source>/<LO1>/<CPU>` °C) and `MAN:*` exist only for it (guide); a later row.

## 4. Schema

P5r implements the rows marked P5r. Ids and tags are those of the other plugins for the same function (device model §5); the network analyzer's window, points, averaging and
`continuous` use the spectrum tags: they describe any swept window. The schema is the mode's: a mode switch is a schema change, so the generator mode has the generator rows, the
analyzer mode the analyzer rows with its tracking generator, and so on. "Command" columns use §2's short forms; "field" means the settings read of §2c. No groups.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (`SA`), `network_analyzer` (`VNA`), `generator` (`GEN`) | rw | yes | `device.mode` | `DEV:MODE?` / `DEV:MODE` | P5r |
| `sweeping` | boolean | the acquisition of the mode runs; in the network analyzer mode the stimulus is on | r | no | | `X:ACQ:RUN?` | P5r |
| `firmware`, `hardware` | text | e.g. `1.6.5`, `1 Rev.B` | r | no | | `DEV:INF:FWREV?`, `DEV:INF:HWREV?` at open | P5r |
| `status.pll_unlocked`, `status.level_error` | boolean | | r | no | | `DEV:STA:UNLO?`, `DEV:STA:UNLEV?` | P5r |
| `status.adc_overload` | boolean | | r | no | | `DEV:STA:ADCOVER?` (also the frame's `overload`) | P5r |
| `temperature.source`, `temperature.lo`, `temperature.cpu` | real, °C | hardware version 1 | r | no | | `DEV:INF:TEMP?` | later |
| `reference.input`, `reference.output` | choice | `internal`, `external`, `auto`; 0, 10, 100 MHz | rw | yes | | `DEV:REF:IN`, `DEV:REF:OUT` | later |
| **network analyzer** | | | | | | | |
| `sweep.start`, `sweep.stop` | real, Hz | `MINF` to `MAXF` (0–6 GHz on the bench unit) | rw | yes | `spectrum.start`, `spectrum.stop` | `VNA:FREQ:START?`, `STOP?` / window rule (§2c) | P5r |
| `sweep.center`, `sweep.span` | real, Hz | center within the range; span 0 to `MAXF − MINF` | rw | yes | `spectrum.center`, `spectrum.span` | derived from start and stop | P5r |
| `sweep.points` | integer | 2 to `MAXP` | rw | yes | `spectrum.points` | `VNA:ACQ:POINTS` | P5r |
| `if_bandwidth` | real, Hz, log scale | `MINIFBW` to `MAXIFBW` | rw | yes | `vna.if_bandwidth` | `VNA:ACQ:IFBW` | P5r |
| `trace[1].average_count` | integer | 1 and up; one count for every trace (the GUI has one) | rw | yes | `spectrum.average_count` | `VNA:ACQ:AVG` | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW` (−40 to 0 on the bench unit), coerced (§2a); the stimulus level, on during a sweep | rw | yes | `generator.level` | `VNA:STIM:LVL` | P5r |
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
| `generator.output` | boolean | the tracking generator is on | rw | yes | `generator.output` | `SA:TRACK:EN` | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `SA:TRACK:LVL` | P5r |
| `generator.offset` | real, Hz | −`MAXF` to `MAXF`: the frequency offset from the sweep (the GUI constrains it when the window changes; the read-back reports it) | rw | yes | | `SA:TRACK:OFF` | P5r |
| `generator.port` | choice | `port1`, `port2` | rw | yes | | `SA:TRACK:PORT` | P5r |
| tracking generator normalization | | | | | | `SA:TRACK:NORM:*` | later |
| **generator** | | | | | | | |
| `generator.frequency` | real, Hz | `MINF` to `MAXF` | rw | yes | `generator.frequency` | `GEN:FREQ` | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `GEN:LVL` | P5r |
| `generator.port` | choice | `port1`, `port2`; kept while the output is off | rw | yes | | `GEN:PORT` | P5r |
| `generator.output` | boolean | | rw | yes | `generator.output` | `GEN:PORT` (0 is off) | P5r |

Not offered: `ref_level`, `display.range`, `attenuation`, `preamp`, `sweep_time`, `rbw.auto`, `unit.power` — the LibreVNA has none of them.

## 5. Safety and tests

### Safety ([bench rules](../development/hardware_bench.md))

- **The plugin limits nothing beyond the device.** Levels range over the device's own limits (§2a); the generator, the tracking generator and the stimulus can be switched on. Only
  `*RST`, `DEV:UPDATE`, `MAN:*` and the writes to the stored configuration are never sent (§2).
- **Bench facts.** Port 1 goes through a 3 dB attenuator to LibreSDR RX1A. Port 2 has an antenna, and the owner allows it to transmit, so `full` S-parameters, `S12`/`S22` traces and the
  tracking generator or generator on port 2 are allowed in tests.
- **Level rules of the tests (not of the plugin).** A hardware test writes port 1 at −30 dBm or below (the LibreSDR input then sees at most −33 dBm; rule 1: at most −10 dBm), switches its
  outputs off at the end (the fixture's teardown, also on failure) and needs no other device. A test never assumes the GUI's or the device's configuration: it writes the state it needs
  first.
- Open and close change no state of the device (§2b). The fixture's teardown writes `generator.output` false where the mode has it and destroys the device; the GUI the plugin started
  ends with it. A test that attaches starts its own GUI as a child process on a random port and stops it by the PID of its process object (rule 7); it never attaches to a GUI it did not
  start.
- The LibreCAL (USB `1209:4122`, product `LibreCAL`) is never touched: the plugin opens no serial port and no USB device, and the headless GUI uses the LibreCAL only through a
  dialog that does not exist without a window (source: `LibreCALDialog` creates the device; no SCPI command references it). Calibration with the LibreCAL therefore cannot be driven
  through SCPI: it is done by a person in a GUI window, which saves a calibration file.
- **Calibration is not in step P5r.** The step reads the active type (`calibration.active`, the frame's `uncalibrated`) and delivers uncalibrated or GUI-calibrated data as the GUI has
  it. The next calibration step adds `calibration.load` (a file saved from the GUI) and, if wanted, the standards measurements (`VNA:CAL:ADD`, `MEASURE`, `ACTivate`) with a `prompt` per
  standard; the LibreCAL stays a GUI-window job.
- No firmware update, no factory reset, no `MAN:*`, no write to the device's stored configuration (the amplitude, receiver and source calibrations are written only by GUI dialogs). The
  private GUI's preferences go to its own folder, which is deleted.
- Every hardware test has a CTest `TIMEOUT` (below).

### Unit tests (suite `LibreVna`, `rfbench_ut_librevna`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/librevna/` with `src/` (`address.cpp`, `parse.cpp`, `gui_process.cpp`, `window.cpp`, `schema.cpp`, `settings.cpp`,
  `read_write.cpp`, `acquire.cpp`, `librevna_device.cpp`, `driver.cpp`, `plugin.cpp`), `src/include/`, `src/include_private/`, `tests/` (`ut_pure.cpp`, `ut_open.cpp`, `ut_write.cpp`,
  `ut_acquire.cpp`, `ut_replay.cpp`, `hw_librevna.cpp`, `fake_gui.hpp`, `test_support.hpp`), `tests/data/`.
- **Scripted replies.** `fake_gui.hpp` is a stateful stand-in for the GUI, scripted from this document, not recorded; it logs every command, and flags a command it does not list or
  that is on the never-send list. Its `ut_*.cpp` tests carry that remark in their top comment.
- **Recordings.** `tests/data/ALibreVna<HardwareTest>.jsonl` is a copy of the file the hardware test recorded (2026-12-12, bench unit); the GUI-start step is not in a recording (the
  stream starts at `*IDN?`). `NoLibreVnaRecordingContainsAnUnlistedCommand` feeds every command of every recording to the fake GUI and the guard. `ut_replay.cpp` replays the open and the
  mode switches of the bench. Allowed edits to a recording: `quiet` lines, the deletion of `FIN?` polls, a hand-written reply for what a hardware test must not provoke.
- Tests: the locator (`ALibreVnaLocatorParses…`, every refusal of §1), `ALibreVnaIdnIsRecognized`, `TheNeverSendListIsRefusedInEverySpelling`, `EveryCommandThePluginSendsPassesTheGuard`;
  discovery (no socket, a configured serial form not listed twice, no GUI installed lists nothing), `TheLibreVnaModuleLoads`; open (the exact command lists of §2b, serial and attach form,
  all three modes; refusals `busy`, `unsupported`, `disconnected`; a failed open stops its GUI and removes its folder; a cancelled open) and close (only `DEV:DISC` of its own session, the
  attached GUI left as it was, the folder and process gone, during a sweep); write (the window as one `START` and one `STOP` in that order, request order of center and span,
  start above stop `coerced`, a negative span `rejected`, values the GUI clamped `coerced`, levels coerced to the device's limits, the analyzer's settings read back, refusals, mode
  switches and `schema_changed`, the generator mode, the tracking generator, the traces of an S-parameter set, `continuous` sends nothing); read; run; acquire (one sweep in each mode,
  single sweep mode set once, continuous, pause with the sweep pending, idle, a stalled sweep, the GUI ending, an unplugged LibreVNA, the status poll, progress, a non-uniform axis, a
  calibrated GUI, no frame in the generator mode).

### Hardware tests (suite `LibreVnaHardware`, `rfbench_hw_librevna`)

- Two tiers (plan P5h2). **Basic** (label `hardware`, `TIMEOUT 180`; the runner test `hardware;hw_long`): communication and the plugin's own behaviour, no assertion about what is cabled to the RF
  ports and no output switched on. **Advanced** (label `hardware_rf`): skip unless `RFBENCH_RF_SETUP` names the cabling the test needs — `librevna_thru` (port 1 through 3 dB to port 2) for the
  S21 measurement and the test that switches the generator on. Three hardware `gtest_discover_tests`
  calls in `plugins/librevna/CMakeLists.txt` (the two advanced tests share one registration). Every test skips unless `RFBENCH_HARDWARE=1` and `discover` lists a `librevna:` address (the LibreVNA on USB and LibreVNA-GUI installed), with a
  message naming what is missing; recordings go to `$RFBENCH_RECORD_DIR/<test>.jsonl` when set. No test needs another device open at once.
- **Test rules, not plugin rules.** A test never assumes a configuration: it writes the state it needs first. Port 1 stays at −30 dBm or below. The fixture's teardown writes
  `generator.output` false and destroys the device, and the test fails when a private GUI of the plugin is still running afterwards.
- **Standard network analyzer write**: `mode` `network_analyzer`, `sweep.start` 400 MHz, `sweep.stop` 500 MHz, `sweep.points` 101, `if_bandwidth` 10 kHz, `trace[1].average_count` 1,
  `generator.level` −30 dBm. **Standard analyzer write**: `mode` `analyzer`, `sweep.center` 433.92 MHz, `sweep.span` 2 MHz, `rbw` 100 kHz, `detector` `peak`, `trace[1].average_count` 1.

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `ALibreVnaIsDiscoveredAndOpens` | basic | `discover`: one entry for the serial; `Driver::open` returns in < 15 s (Q6 logged); the label starts `LibreVNA `; `read({})` has every readable id |
| `ALibreVnaSweepsTheAnalyzerOnce` | basic | standard analyzer write; one frame: 1001 finite levels, `x` equals the window; `sweeping` false after `idle`; duration logged (Q1). |
| `ALibreVnaSweepsTheNetworkAnalyzerOnce` | basic | standard network analyzer write; one frame: channels `s11`, `s21`, 101 finite complex points each, `x` equals the window, `uncalibrated`; `sweeping` false after `idle` |
| `ALibreVnaReadsBackAndCoercesEverySetting` | basic | IF bandwidth 0.001 Hz, 1 point and −90 dBm are `coerced`; window start above stop; RBW 1 Hz `coerced`; detector, trace mode and RBW read back |
| `ALibreVnaSwitchesModes` | basic | analyzer → network analyzer → analyzer → generator → analyzer; each mode reads back and the schema has the mode's ids |
| `ALibreVnaWritesBackTheS12AndS22Traces` | basic | `s_parameters.select` `full`: four channels, one frame; `forward`: two |
| `ALibreVnaDrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose` | `hardware_rf`, `librevna_thru` | the test switches the generator on, which needs port 1 through 3 dB to port 2 (P5h2: no basic test switches an output on): tracking generator and generator on at −30 dBm on port 1 read back; after `close` and a reopen the generator output reads false |
| `ALibreVnaCloseDuringASweepReturnsWithin200Ms` | basic | analyzer, RBW 13 Hz at 2 MHz span, `acquire` on a thread; 2 s in, a `close` request: `acquire` returns within 200 ms, the destructor within 200 ms (Q8) |
| `ALibreVnaAttachesToAGuiItStarted` | basic | the test starts the GUI with the plugin's own start function, opens `librevna:127.0.0.1:<port>`, closes it: the GUI still runs; the test stops it by its process object |
| `ALibreVnaRunsInARunnerForSixtySeconds` (`hw_long`) | basic | network analyzer, standard write, a `DeviceRunner`: ≥ 1 frame within 15 s; a `write` of `if_bandwidth` 20 kHz during acquisition delivers its values; at 30 s `continuous` false: no frame until 55 s; sequences non-decreasing; never `unresponsive` |
| `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` | `hardware_rf`, `librevna_thru` | standard network analyzer write; the median of |S21| in dB is above −15 dB; skips unless `RFBENCH_RF_SETUP` names the thru. |

### Recordings made

`ALibreVnaIsDiscoveredAndOpens`, `…SweepsTheAnalyzerOnce`, `…SweepsTheNetworkAnalyzerOnce`, `…ReadsBackAndCoercesEverySetting`, `…SwitchesModes`, `…WritesBackTheS12AndS22Traces`,
`…DrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose`, `…CloseDuringASweepReturnsWithin200Ms`, copied to `tests/data/`.

## 6. Open questions

Settled by the bench runs of 2026-12-12 (all through the plugin's private GUI): Q2 (`FIN?` is `FALSE` at once after `RUN` and `TRAC:DATA?` after `TRUE` holds the new sweep, in both modes;
a 55 s run of continuous sweeps in a runner delivered frames and stopped on `continuous` false), Q3 (a fresh GUI has the VNA traces `S11`, `S12`, `S21`, `S22` and the analyzer traces
`PORT1`, `PORT2`; `TRAC:NEW`, `PARAM` and `DEL` work: `full` gives four channels, `forward` two), Q8 (`close` during a sweep: the destructor took 11 ms), Q12 and Q13 (a start above the stop
is `coerced` onto the written edge, an IF bandwidth below 6 Hz, 1 point and −90 dBm are `coerced`; limits of the bench unit: MINIFBW 6, MAXIFBW 50000, MAXP 4501, RBW 13–111500 Hz,
−40 to 0 dBm), Q14 (`VNA:CAL:ACTIVE?` is `None` without a calibration), Q17 (`SA:ACQ:FREQ?` is 0 at the start of a sweep and then follows it). Q4 does not apply: port 2 may transmit.
Q1 in part: one network analyzer sweep of 101 points at 10 kHz took 0.77 s, one analyzer sweep of 2 MHz at RBW 100 kHz took 5.25 s. Q6 in part: open with the GUI start takes 0.15–0.17 s.
Q5 and Q10 need the LibreSDR and are not run here: the thru test skips.

Not settled without a receiver, a second program or another condition. Each is measured by the test named and written into the place named before the code relies on it.

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| Q1 | Network analyzer sweep time at 501 points at 1 kHz and 1001 at 100 Hz; analyzer sweep time over wider spans and lower RBW; whether the 20 ms poll loses more than 10 % at any usable setting (if so, the streaming servers) | `ALibreVnaSweepsTheNetworkAnalyzerOnce`, `…TheAnalyzerOnce` with other settings | §2d, §3 |
| Q5 | The LibreSDR sees the stimulus tone on RX1A while the network analyzer runs after `DEV:CONN` (the GUI runs it at −40 dBm, recorded); the private configuration's keys `Acquisition.alwaysExciteBothPorts` and the two levels are honored | the open with the LibreSDR | §2b |
| Q6 | What `DEV:CONN` does when another program holds the LibreVNA: the answer of `DEV:CONN?`, a hang, or a GUI-side dialog | `ALibreVnaIsDiscoveredAndOpens`, with a second GUI holding the device | §2b |
| Q7 | The GUI listens on every interface (source); `ss -ltn` of the private GUI shows `0.0.0.0:<port>` | `ALibreVnaIsDiscoveredAndOpens` | §1 |
| Q9 | The `AVERAGE` detector's mean is of power or of voltage (the manual says "average"); the `NORMAL` detector is Rosenfell | analyzer against a CW tone from the LibreSDR | §4 |
| Q10 | |S11| of port 1 → 3 dB → LibreSDR RX1A, uncalibrated: its level; the median |S21| of a thru | `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` with the cabling | §5 |
| Q11 | The x axis of a zero-span and a power sweep, and `FREQ?`/`TIME?`/`POW?` during them; the device model §6 zero span (the level at the center against time) is what the analyzer mode should deliver — its implementation goes with Q4 | a test with `sweep.span` 0 | §2d |
| Q15 | `DEV:STA:ADCOVER?` is latched or live, and when the GUI clears it | `ALibreVnaSweepsTheNetworkAnalyzerOnce` with an overload | §2d |
| Q16 | What the GUI does when the LibreVNA is unplugged during a sweep: `DEV:CONN?` answers `Not connected`, `FIN?` stays `FALSE` | an unplug | §2d |
| Q18 | Whether `VNA:ACQ:AVGLEV?` counts completed sweeps (guide's table) so the progress of §2d is monotone | `ALibreVnaSweepsTheNetworkAnalyzerOnce` with 4 averages | §2d |
| Q19 | Answered 2026-12-12. Cause: connecting a GUI to the LibreVNA too soon after the previous GUI's disconnect. `ALibreVnaIsDiscoveredAndOpens` then `ALibreVnaSweepsTheAnalyzerOnce` as separate runs: 0 s gap, 4 of 4 sweeps stalled; 0.3 s, 0.6 s, 1 s and 5 s gaps, 10 of 10 sweeps started. STOP at close, a second `RUN`, mode toggles and pauses before `RUN` did not cure it; `DEV:DISC` + `DEV:CONN` in the session did but crashed the GUI in 3 of 8 tries. With the 500 ms wait before every connect the full hardware suite passed 5 runs in a row; a `STOP` at close is not needed | the hardware suite | §2b, §3 |
