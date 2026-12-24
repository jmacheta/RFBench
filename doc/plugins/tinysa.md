# Plugin `tinysa`: tinySA Basic and Ultra

## 1. Identity and connection

- USB CDC serial, USB ID `0483:5740` or `1781:0a44` **and** USB product string starting with `tinySA` (`tinySA` Basic,
  `tinySA4` Ultra). `0483:5740` is the generic STM32 virtual COM port, shared with NanoVNA and development boards; its USB
  serial is `400` on every unit (ChibiOS default), so `Found::serial` is empty. Newer firmware enumerates as `1781:0a44`
  (manufacturer `tinysa.org`) with a unit serial, which `Found::serial` reports (bench, 2026-12-10).
- Discovery lists every port of `DiscoveryContext::serial_ports` with this identity and opens none. A configured address
  `tinysa:<path>` (device model §10) is listed under that address when `<path>`, with symlinks resolved
  (`std::filesystem::weakly_canonical`), is such a port; that port is then not listed again under its own path. When two
  configured addresses resolve to the same port, only the first is listed. Any other configured `tinysa:` address is not
  listed.
- 115200 baud (the value is ignored by USB CDC). Address: `tinysa:<tty path>`, e.g. `tinysa:/dev/ttyACM1`;
  `?record=<file>` records the session.
- Bench unit: tinySA ULTRA+ ZS407, firmware `tinySA4_v1.4-347-gb87432b` (2026-12-10; the recordings hold the earlier build
  `tinySA4_v1.4-200-g26fc821`), hardware V0.5.4 (MAX2871). `version` prints the
  firmware and hardware lines; the first line of `info` is the model (`tinySA ULTRA+ ZS407`).

## 2. Shell protocol

- A command is a line ending with `\r`. The device echoes the command, prints its output lines ending with `\r\n`, then the
  prompt `ch> `.
- Frequencies are sent as integers everywhere (`scanraw 90000000 110000000 450`): the firmware reads `90e6` as 90 Hz (bench,
  2026-12-10).
- An unknown command prints `?`. A command without its arguments prints `usage: ...` and, for many, the current value on the
  next line (`rbw` → `usage: rbw 0.2..850|auto` then `10kHz`).
- The device processes one command at a time and reads nothing while a command runs.
- `scan` prints levels of −100 dBm as `-:.000000e+01`; `scanraw`, which the plugin reads (§2b), gives −100 dBm as the uint16 2368.
- The plugin waits at most 2 s for the prompt after a command (sweeps excepted, §2b).
- A reply belongs to the command whose echo it carries. A reply without the echo of the command just sent is the late
  reply of an earlier one: the plugin skips it and reads on until the command's own time limit, also while it reads a
  scan. The echo of a discarded trigger scan and its `{}` flush may stand ahead of the command's echo (§2b). Two sends of
  the same command are not told apart.
- Known replies (bench unit; between the echo and `ch> `): `version` → `tinySA4_v1.4-200-g26fc821` (the
  2026-12-10 build answers `tinySA4_v1.4-347-gb87432b`, §1) / `HW Version:V0.5.4
  max2871`; `info` → `tinySA ULTRA+ ZS407` then copyright and version lines; `rbw` → `usage: rbw 0.2..850|auto` / `30kHz`
  (unit Hz, kHz or MHz); `attenuate` → `usage: attenuate 0..31|auto` / `   0`; `vbat` → `4248 mV`; `sweep` →
  `85957684 105957684 450`; `sweeptime` → `usage: sweeptime 0.003..60` / ` 500ms` (recorded: milliseconds below 1 s, seconds at
  or above 1 s (` 500ms`, `    2s`, `   30s`, `23.31s`); a written time below the span's minimum is raised and prints the
  raised value: `sweeptime 0.5` at 88–108 MHz with RBW 10 kHz read back `4.159s`); `status` →
  `Resumed` (recorded, while the device runs); `trace` → one line per configured trace (`1:`, `2:`, …), each of the form
  `1: dBm -20.000000000 10.000000000 ` (bench, 2026-12-11; a re-recording prints `1:`, `2:` and `4:` with the same
  values): trace number, unit dBm, then the reference level in dBm (the top of the screen) and the scale in dB per
  division, plain decimals with nine digits; the plugin reads the first line, trace 1.
- `trace reflevel <dBm>` and `trace scale <dB/div>` write the two values; numbers go as plain decimals (`-20`, `10`), never
  `e` notation. `trace reflevel` takes any number and reads it back unchanged (bench, 2026-12-11: −200 to 100, decimals);
  `trace scale` rounds the written scale up to the ladder {0.5, 1, 2, 5, 10, 20} and clamps it at 20, whatever the
  reference level is (bench, 2026-12-11: 3 and 4 read back 5, 8 reads back 10, 25 to 200 read back 20). The plugin sends
  no other `trace` form: `trace store`, `trace clear`, `trace subtract` and a unit change are not offered. Each command
  costs ~120 ms.

### Further commands (bench 2026-12-14, tinySA ULTRA+ ZS407, fw `tinySA4_v1.4-347-gb87432b`)

The answers of the commands, as probed through the shell (queries first; every write restored after):

| Command | Answer and behaviour |
| --- | --- |
| `trigger` | the usage lines `trigger {value}` / `trigger {auto\|normal\|single}`; no current value — the trigger state is not reported |
| `trigger auto`, `trigger normal`, `trigger single` | accepted silently; no read-back |
| `trigger <level>` | any number accepted silently (probed: 0, ±60, ±100, ±200, 30.5, 1e3); not reported; the wiki says the level is in the selected unit and the device has no unit selection for the trigger (the `trace` units are not offered, §2), so dBm |
| `trigger external` | the usage lines — **rejected by this firmware**, although the wiki gives the Ultra an external trigger (pulses on the audio jack); not offered |
| `ext_gain` | `usage: ext_gain -100.0..+100.0` and the current value — readable |
| `ext_gain <dB>` | accepted; the device does not clamp (150 and −150 read back as written); the plugin clamps to the range (§4) |
| the effect of `ext_gain` | the device applies it to the measured levels: `ext_gain 10` shifted every `scanraw` level −10.0 dB and `ext_gain -10` +10 dB (90–110 MHz, RBW 100 kHz, 2026-12-14) |
| `lna2` | `usage: lna2 0..7\|auto`; no current value |
| `lna2 0..7`, `lna2 auto` | accepted silently; `lna2 8` and `lna2 foo` are accepted too (the firmware's error checking is limited, wiki); `lna2 0` raised the levels ≈ 32 dB and `lna2 7` left them (max −71.9 → −39.4 dBm, measured) |
| `agc` | `usage: agc 0..7\|auto`; no current value; `agc 7` raised the levels ≈ 23 dB (measured); `agc 8`, `agc foo` accepted |
| `ultra` | `usage: ultra off\|on\|auto\|start\|harm {freq}`; no current value; not on the wiki's command list — the purpose is unverified |
| `ultra off`, `ultra on`, `ultra auto`, `ultra harm <f>` | accepted silently; `ultra start` and `ultra foo` answer the usage — rejected |
| `avoid` | `usage: avoid auto\|off\|on\|dump`; no current value; this is the device's spur-avoid command (`spur avoid` answers the `spur` usage) |
| `avoid auto`, `avoid off`, `avoid on` | accepted silently; `avoid dump` is accepted and prints nothing; `avoid foo` answers the usage |
| `calc 1` | the usage line and the current mode in caps (`OFF`, `MAXH`) — readable |
| `calc 1 off\|minh\|maxh\|maxd\|aver4\|aver16\|aver\|quasi\|log\|lin` | the usage lists these ten; probed: `off`, `maxh`, `aver4`, `log`, `lin` — accepted silently (`log` and `lin` on the Ultra); `calc 1 foo` answers the usage and the current mode |
| the effect of `calc` on `scanraw` | none: with `calc 1 maxh` consecutive scans do not accumulate (per-point comparison at 50–58 % ≥, i.e. noise; 2026-12-14) — `calc` is the device's display/sweep engine mode |
| `mode input` | accepted; behaves as the low input (`scanraw` levels identical to `mode low input`) |
| `mode high input` | the usage `mode [low] input\|output` — **rejected by this firmware**; the high input is the Basic's, and no Basic is on the bench (unverified); not offered |

### Screen capture, samples per point and the direct path (bench 2026-12-24)

| Command | Answer and behaviour |
| --- | --- |
| `capture` | the echo, then the screen row by row, two bytes a pixel (RGB565, high byte first; 480×320 on the Ultra: 307200 bytes in ≈ 0.4 s), then the prompt. The pixels are binary and may hold the prompt's bytes, so the reply is read by its length. The colours of the converted picture are the screen's (yellow trace, green battery). The Basic's 320×240 is from the published firmware, **unverified** |
| `repeat <n>` | accepted silently, the firmware takes 1..10000; the device averages `n` readings for every point: at 40–45 MHz the spread of a point fell from 2.8 to 1.4 and 0.7 dB at 4 and 16, and a scan took 0.5, 1.0 and 2.8 s |
| `repeat` | prints nothing and **sets 1**: it is no query, and the plugin never sends it |
| `direct` | `usage: direct {start\|stop\|on\|off} {freq(Hz)}`; no current value |
| `direct on\|off`, `direct start\|stop <Hz>` | accepted silently; inside the direct band (965–985 MHz unless set) the input takes another signal path, without the first mixer: at 960–990 MHz the noise floor read 14 dB higher with it on; at 800–830 MHz nothing changed |

### Generator and calibration output commands

Usage lines, replies and effects are the bench unit's (fw `tinySA4_v1.4-347-gb87432b`, 2026-12-23), the effects seen as leakage by a
receiver beside it at 433.92 MHz.

- `mode low output` emits nothing until `output on`; it sets 10 MHz as the frequency and 2 s as the sweep time. `output off` and
  `mode low input` end the emission. Back in the analyzer mode the window is 0-900 MHz, the RBW 850 kHz, the attenuation 0 dB.
- In the generator mode `level` without a number prints `usage: level -76..-6`, at 10, 433 and 800 MHz alike; the plugin takes
  the parameter's range from it. The emission follows the level from about -17 dBm down; above that it stays the same.
- AM and FM show in the spectrum; 5 kHz of deviation spread the carrier over 13 kHz.

| Command | Usage and notes |
| --- | --- |
| `modulation` | `off\|am\|fm\|freq\|depth\|deviation\|burst\|period\|ontime\|count\|trigger\|ctcss [value]`; the plugin offers `off`, `am`, `fm` (Ultra) and `off`, `am`, `nfm`, `wfm` (Basic, from the wiki) |
| `modulation freq <Hz>` | whole Hz (the firmware reads an integer); 50..6000 by the published firmware source, the CTCSS tones included; 10000 is taken without a message |
| `modulation` | prints the usage line: the plugin offers `burst` and the CTCSS switch only when the line lists them |
| `modulation burst`, `modulation period <s>`, `modulation ontime <s>`, `modulation count <n>` | the carrier keyed on and off; accepted silently, none read back. The published firmware holds the period to 2 µs..89 s and the on time to 1 µs inside the period. Seen by a receiver beside it at 433.92 MHz: 10 / 2.5 ms read 10.001 / 2.48 ms, 20 / 1 ms read 20.0 / 0.99 ms |
| `modulation count`, `modulation trigger` | count 0: bursts without end; else nothing until `modulation trigger`, then that many (5 counted) |
| `modulation ctcss` | prints `on` or `off` |
| `modulation ctcss on\|off` | FM with a modulation frequency below 255 Hz: on sends the tone at about 15 % of the deviation and a harmonic of it near 1 kHz (89 Hz: 976 Hz seen); off sends the tone alone. The device keeps it in its configuration |
| `modulation depth <%>`, `modulation deviation <Hz>` | 150 % and 1 MHz are taken without a message, what they do is **unverified**; the source keeps the deviation in 100 Hz steps |
| `levelchange <dB>` | `-90..+90` |
| `sweep start\|stop\|span <Hz>`, `sweeptime <s>` | the one sweep window and sweep time are the generator's sweep in the generator mode; `sweep` and `sweeptime` print them |
| `caloutput` | `off\|30\|15\|10\|4\|3\|2\|1` (MHz); taken in both modes, prints no state; the signal at the CAL connector is **unverified** |
| `output` | `on\|off\|normal\|mixer`; only `on` and `off` are used |

A setting the firmware answers with a `usage:` line is rejected. There is no high output: the usage of `mode` is
`mode [low] input|output`. A mode change resets the generator's settings.

### Channel power and the other measurements

Usage of `measure`:
`off|harmonic|oip3|phase_noise|snr|3db_width|occupied_width|am|fm|thd|channel_power|nf_tinysa|nf_store|nf_validate|nf_amp|linear [value]..`.
Observed on the bench unit (2026-12-23):

- `measure channel_power <center> <width>` sets the device's window to three widths around the centre and changes RBW,
  attenuation (to 0 dB), sweep time and reference level.
- `channel` prints `channel[1] : -98.2` to `channel[3]`: the lower, main and upper channel. The values change only on a
  sweep of the device's own; after a `scanraw`, or right after a new `measure`, they are the old ones. `waitscan 1` runs one
  such sweep and leaves the device `Paused`; `resume` continues.
- `measure off` restores none of the settings, and the printed sweep time stayed longer than before the measurement even
  with every readable setting written back.

The other results (harmonics, OIP3, phase noise, SNR, widths, AM depth, deviation, THD, noise figure) have no command that
prints them; `marker` prints index, frequency and level of the enabled markers. They are on the device's screen and are
not offered.

## 2a. Models

Model rule: Ultra when the first line of `version` starts with `tinySA4_`, Basic when it starts with `tinySA_`; among
Ultras, ZS407 when the first line of `info` contains `ZS407`. Any other reply is `Error{Code::unsupported}` naming it.

| Model | Frequency range | Points | RBW values, kHz |
| --- | --- | --- | --- |
| Ultra ZS407 (`info` `tinySA ULTRA+ ZS407`) | 0–7.3 GHz | 450 | 0.2, 1, 3, 10, 30, 100, 300, 600, 850 |
| other Ultra | 0–6 GHz | 450 | as above |
| Basic | 0.1–350 MHz (low input) | 290 | 3, 10, 30, 100, 300, 600 |

The RBW values are the plugin's `allowed` list: a written RBW goes out as the nearest of them and is reported `coerced` when it differs. Ranges are those of the low input; the
plugin does not offer the Basic's high input.

## 2b. Open and acquire

`Driver::open` first looks the tty up in `list_usb_serial_ports()` and returns `Error{Code::unsupported}` unless it matches
§1. `open_tinysa` starts at the stale-input drain (§3): it reads with `read_until("ch> ", 50 ms)` in a loop until 300 ms pass
without a read returning (cap 3 s), sends `\r`, reads to `ch> ` — a running scan leaves the device deaf, and this read then waits up to 10 min, calling
`busy_until(time_point::max(), "waiting for a running scan")` after 2 s without a prompt, as the close paragraph below says — drains again (the same 300 ms rule,
cap 3 s), and only then sends in this order: `version`, `info`, `sweep` (prints
`<start> <stop> <points>`) for the window, and `rbw`, `attenuate`, `sweeptime`, `trace`, `vbat`, `status` for the values — every one of them a read: the open changes nothing (device model §4).
`Schema::device_label` is the first line of `info` and the firmware version, e.g. `tinySA ULTRA+ ZS407
(tinySA4_v1.4-347-gb87432b)`. After open the plugin's copy of start, stop, points, the reference level, the display range
and every value it read is the source of truth; `sweep start/stop` are sent on writes so that the device display matches,
but each scan passes the window explicitly. The reference level and the display range are read from `trace` at open, whenever `read` asks for either id (a
refresh), after a write that touches them, and in the periodic status read next to `vbat` while stopped — never per frame.

The open reads the device's settings and changes nothing (device model §4): it sends no `output off` and no `mode low input`,
and the RBW, attenuation, LNA and spur-removal settings stay as the device holds them. The device reports no RBW or
attenuation auto state, no LNA state and no spur-removal state (§3), so `rbw.auto`, `attenuation.auto`, `preamp` and
`spur_removal` hold no value until a write sets them (device model §4.2); `rbw` and `attenuation` read the resolved values
the device prints. The device prints no mode either — a bare `mode` answers its usage (`usage: mode [low] input|output`,
bench 2026-12-12) — so after the open `mode` holds no value, and the acquisition sends the mode it needs: `mode low input`
once, when the plugin does not know the device is in the low input (§4). The device cannot scan in another mode. The open
does not resume a paused device either: a `scanraw` answers while the device is `Paused` (bench 2026-12-12), and the run
state stays as the device holds it. Close changes nothing: the destructor reads nothing and sends nothing, so a running
generator mode and an RF output stay as the device holds them — putting anything back would switch an RF output on.
A written window edge outside the model range is `coerced` to the nearest limit (device model §4.2): the plugin clamps
it to the model range before the window math, and the derived window stays inside the model range. A window entry that
would leave start above stop is `coerced`, not rejected: the written edge wins and the other edge moves to it — the
device's own rule (bench, 2026-12-11: `sweep start 118000000` with stop 108000000 reads back `118000000 118000000 450`;
`sweep stop 108000000` with start 118000000 reads back `108000000 108000000 450`) — so the span becomes 0, the smallest
the device accepts; a zero-span window stands and `scanraw` answers it (bench, 2026-12-11: `scanraw 88000000 88000000 10`
printed 10 groups in 0.2 s). A write that ends with start equal to stop applies as a zero-span window: the frame's `x` is
then `Grid{0, sweep_time, count}` in `s` — the level at the center frequency against time over the sweep time the device
holds (device model §6). The device's zero-span sweep time is the written value when a write carries `sweep_time` and its
minimum when the window alone is written (bench, 2026-12-13: the `sweeptime` read-back after `sweep start/stop 104169265`
printed `1.8ms`); the `scanraw` duration tracks neither (bench, 2026-12-13: 10/100/450 points at `sweeptime` 10 s took
0.124/0.130/0.147 s, 450 points at 0.02 s took 0.233 s — the firmware stretches the sweep only in its own sweep loop,
which `scanraw` bypasses), so the frame's `x` ends at the plugin's copy of the device's `sweeptime`. The entries apply
in request order, collapsing at the entry that inverts the window, so a write that moves both edges ends on the edge
written last (device model §4.2). A `sweep.span` entry with a negative span rejects every window entry — there is no
edge to keep; a span above the model range is `coerced` to the largest one. The window entries of a coerced write are
`coerced` with the window the device holds.

The device recomputes the values it couples: in RBW auto it picks the RBW from the span, and it sets the sweep time from
the span and the RBW (recorded bench session, 2026-12-12: 98.0–98.1 MHz at auto RBW holds 1 kHz and 1.857 s, 88–108 MHz
holds 100 kHz and 192 ms; `rbw 100` by hand at 98.0–98.1 sets 192 ms). A write that sent the window, `rbw` or `rbw.auto`
reads `rbw` and `sweeptime` back once per write (§2c); an attenuation write recomputes neither (measured the same day),
so it reads back `attenuate` only.

A write applies all its window entries first, then the other entries in request order: a window change makes the device raise a sweep time below the new
span's minimum, so a sweep time in the same write holds for the final window. A `mode` entry written ahead of the first window entry goes before the window,
which only the analyzer mode has.

A `read` queries the device again for `rbw`, `attenuation`, `sweep_time` (`generator.sweep.time` in the generator mode), `ref_level`, `display.range`, `ext_gain`, `trace[1].mode`, `battery` and
`status`; the window, the points and the mode answer the plugin's copies. When the `rbw`, `attenuation`, `sweep_time`, `ext_gain` or `trace[1].mode`
it held has changed on the device (front panel), the settings sequence rises.

Acquire repeats `scanraw <start> <stop> <points>` (once per `single_sweep` when `continuous` is false; while stopped,
`acquire` sends `vbat` and `trace` when 10 s have passed since the last one, reports the values that differ with `changed`, and returns;
in the generator mode it sends only `vbat`, sends no scan and leaves the output as it is). Before a scan it sends
`mode low input` once when the plugin does not know the device is in the low input (§2b) and then reads `rbw`,
`attenuate` and `sweeptime` again, which a device leaving the generator mode resets. Only this three-argument form: every
other option starts an endless binary stream and is on the never-send list. The device sweeps, then answers `{`,
`points` groups of three bytes — one `x` byte the plugin does not read (the frame's `x` grid comes from the window) and a
uint16 little endian whose value / 32 − 174 is the level in dBm, equal to `scan`'s levels — then `}`, then `ch> ` (bench,
2026-12-10). One frame is one `scanraw` and nothing else, unless a setting changed. The estimate is the duration of the last scan with the same settings sequence plus 20 %; before that scan it is the
plugin's copy of the device's `sweeptime` (which the device raises to what the span and RBW need) × 1.2 + 0.5 s. Bench
unit: `sweeptime` 23.31 s took 27.5 s, 2 s took 2.19 s, 462 ms took 0.45–0.57 s, and 4.159 s at 88–108 MHz took 8.3 s
(recorded; the extensions cover that one). When it exceeds 2 s the plugin calls
`busy_until(now + estimate)` before the `scanraw`; when a scan runs past `now + max(estimate, 2 s)` the plugin calls `busy_until`
with 50 % more, and again each time. The read waits up to 10 min, or three estimates when that is longer; then the plugin
drops the scan, returns `Error{Code::timeout}` and the next command or `acquire` starts afresh. When the output of a scan for which
`busy_until` was called has been read, the plugin calls `not_busy` unless it sends the next scan with `busy_until` at once.

The scan output is read with `read_until("ch> ", 50 ms)` in a loop; partial input stays in the stream. The plugin locates
the data block by its length — the `{` exactly `points`·3 + 1 bytes before the last `}`, and the `points`·3 bytes between
them — and ignores whatever precedes the block (the aborted-scan flush below); a missing `}` or no `{` at that distance is
`Error{Code::device_error}`. Between slices the
plugin checks `stop_requested()` and extends `busy_until` when needed. On `pause` or `idle`, `acquire` returns at once and the
plugin remembers the scan as pending (its expected end and settings sequence). `read`, `write` and `run` first finish a
pending scan: they call `busy_until` with the remembered end, read the output up to the prompt, and keep the levels as a
pending frame, which the next `acquire` delivers before starting a new scan; a write that changes a `shapes_data` value
drops it. On `close` the plugin returns at once and the destructor does not read; the next open's stale-input drain waits for
the scan's end (up to 10 min) and calls `busy_until(time_point::max(), "waiting for a running scan")` on the open `Progress`
after 2 s without a prompt.

**Trigger and the scan.** `trigger.mode` and `trigger.level` are written with `trigger auto|normal|single` and
`trigger <dBm>`; the device reports neither, so both hold no value until a write sets them (§3). The trigger gates a
zero-span scan only:

- With `normal` or `single`, `scanraw <f> <f> <points>` waits until the level at the frequency crosses `trigger.level`
  and prints nothing before that: with the threshold at the median of the device's own noise it fires in 0.3 s, with the
  threshold far above (60 dBm) or far below (−200 dBm) every level it never does. Lowering the level while it waits does
  not fire the scan; the wait ends and the firmware flushes an empty `{}` block. The plugin calls `busy_until(time_point::max(), "waiting for
  trigger")` once no scan output has come within max(estimate, 2 s), keeps its 50 ms stop checks, and delivers the frame
  when the scan prints (device model §4.5, §5 Trigger). The wait is bounded only by the trigger and by stop requests:
  `pause`/`idle` return with the scan pending, as every pending scan does, and the next `acquire` continues the wait;
  `close` and `cancel` return `Error{Code::cancelled}` at once. The 10 min output limit above does not apply to a scan
  flagged as waiting for its trigger — `busy_until(time_point::max())` is "until an external event" (device model §4).
  What the device does after a `single` wait fires — stopping until it is armed again, as device model §5 says — the
  bench did not measure (only that the zero-span scan waits under `single`); the plugin treats `single` like `normal`
  for acquisition.
- A span scan ignores the trigger: `scanraw` with start ≠ stop printed its points in 0.06 s under `normal` at a level no
  signal reaches (bench 2026-12-14). The plugin writes the trigger settings in every mode; in a span scan they reach the
  device's own sweep engine and its display, and RFBench's frames keep coming: the trigger gates
  acquisition in zero span only.
- A command sent while a zero-span scan waits is answered seconds later (the firmware ends the wait when it processes
  the command) and its reply may carry the aborted scan's `{}` block — on its own line or prefixed to the next value.
  `read`, `write` and `run` therefore do not finish a waiting scan: they discard it (no pending frame) and allow 10 s for
  their next reply. A zero-span triggered scan that is not yet flagged as waiting when the command arrives is read up to
  max(estimate, 2 s) after its start and then discarded the same way; `ask` strips a leading `{}` from the reply body, so the flush never reaches a value. A `scanraw` sent
  after a discard parses the data block by its length (above), because the firmware flushes the aborted scan's `{}` into
  the next scan's output.
- `close` during a wait returns at once (the read is abandoned and the device keeps waiting). The next open's sync `\r`
  ends the wait — measured by `ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait`: the device answers the `\r` seconds
  later, and the open's `busy_until(max, "waiting for a running scan")` (2 s without a prompt) shows that note while it
  does. The aborted scan's `{}` flush does not ride the sync's reply but a later open query the firmware releases it for
  (the bench's `sweep`, as `{}<value>` on one line); `ask` strips the leading `{}` (above), so the open parses its
  queries as usual.

Commands of the bench unit (`help`):
`freq time dac nf saveconfig clearconfig zero sweep pause restart resume wait repeat status caloutput save recall trace
trigger marker line usart_cfg vbat_offset color if if1 lna2 agc actual_freq freq_corr attenuate level sweeptime leveloffset
levelchange modulation rbw mode spur avoid lna direct ultra load ext_gain output deviceid correction calc menu text remark`;
other: `version reset data frequencies scan hop scanraw abort test touchcal touchtest usart capture refresh touch release
vbat help info selftest sd_list sd_read sd_delete threads`.

Not offered: `repeat` without a number (above); presets and SD card files (they write into the instrument).

### Never send

| Command | Why |
| --- | --- |
| `saveconfig`, `clearconfig`, `vbat_offset <v>`, `freq_corr <v>`, `correction ...` with values, `leveloffset ... <v>`, `deviceid <v>`, `usart_cfg`, `if <f>`, `if1` | changes stored calibration or configuration |
| `reset`, `selftest`, `test`, `touchcal`, `touchtest`, `sd_delete` | reboots, self tests needing cables, touch calibration, deletes files |
| `wait` | blocks the shell until a sweep condition; observed to leave the device unresponsive over USB |
| `scanraw` other than `scanraw <start> <stop> <points>` | starts an endless binary stream; the device then answers no command (bench, 2026-12-10) |

## 2c. Commands per frame and per write

Measured on the bench through `rfb serve --log-level trace`; tinySA ULTRA+ ZS407, 90–110 MHz, 450 points, RBW 100 kHz, sweep time 0.2 s. Each command costs
~120 ms (echo + prompt), so the 10 % target is measured against a bare `scanraw` through the plugin's stream, not against the sweep time alone.

| | Commands |
| --- | --- |
| Per frame | `scanraw <start> <stop> <points>`: 1 command, 1 round trip, ~0.5 s — the device's own sweep is the limit; the frame interval is within 10 % of that time (§5). A zero-span scan under `trigger.mode` `normal`/`single` waits for its trigger and reports `busy_until(max, "waiting for trigger")` once no output has come within max(estimate, 2 s) (§2b) |
| Per write | window: `sweep start` + `sweep stop`, plus an `rbw` and a `sweeptime` read-back (the device recomputes the auto RBW from the span and the sweep time from the span and RBW, §2b); `rbw`, `rbw.auto`: 1 command each + an `rbw` and a `sweeptime` read-back each; `attenuate`, `sweeptime`: 1 command each + 1 read-back each; `lna`, `spur`: 1 command each; `sweep.points`, `continuous`: no command; `mode`: 1 command (`mode low input`, `mode low output`) + an `rbw`, an `attenuate` and a `sweeptime` read-back; `generator.frequency`, `generator.level`, `generator.output`: 1 command each (`freq`, `level`, `output`); `generator.modulation*`, `generator.level_change`, `generator.sweep.time`: 1 command each (`sweep.time` + a `sweeptime` read-back); `generator.sweep.start`/`stop`/`span`: 1 command + a `sweep` read-back; `calibration.output`: 1 command (`caloutput`); `ext_gain`: 1 command (`ext_gain <dB>`) + 1 read-back (`ext_gain`); `trace[1].mode`: 1 command (`calc 1 <m>`) + 1 read-back (`calc 1`); `trigger.mode`, `trigger.level`, `lna2`, `agc`, `avoid`, `ultra`: 1 command each, no read-back — the device reports none (§2) |
| Per open | the drain reads the pending input and sends `\r` (no device command), then `version`, `info`, `sweep` and the six value queries (`rbw`, `attenuate`, `sweeptime`, `trace`, `vbat`, `status`) — nine device commands, every one a read (§2b); no state-changing command; the first acquisition sends `mode low input` once and reads `rbw`, `attenuate` and `sweeptime` again (§2b). The open reads neither `ext_gain` nor `calc 1` — a read of those ids queries them (§2b, `read` re-queries the readable values like `rbw`) |

The open sequence reads `trace` (6 value queries); a `trace reflevel <dBm>` or `trace scale <dB/div>` write has one
`trace` read-back; the per-frame cost stays one `scanraw`.

## 3. Quirks

- **Deaf during a scan.** `scan` and `scanraw` sweep and then print the points; with a low RBW and a wide
  span it takes minutes, and the device answers nothing until the scan ends. An
  abandoned scan keeps running; the next command is answered only after it ends. The firmware under the tinysa.org USB ID
  (bench, 2026-12-10) ends an abandoned scan when the port is reopened: the next open succeeds within about 1 s.
- **Stale input at open.** After a power-up the device prints a `tinySA Shell` banner, and bytes left from an earlier session
  — scan output, even a running binary stream — can be pending; it showed as "unknown model, version answered '-9.95e+01
  0.0'" (bench, 2026-12-10). Open drains before its first command (§2b): read until 300 ms pass without a prompt
  (cap 3 s), send `\r`, read to `ch> `, drain again.
- **Generator mode.** The `generator.*` entries exist in the generator mode only (§4). Entering the mode switches no
  output on.
- **No overload flag.** The tinySA's firmware reports no overload: none of the answers its shell gives (§2) says anything
  about an overloaded input — `status` answers the run state — so there is nothing the plugin could read without a
  command of the never-send list or an unprobed one. Its frames therefore never carry `overload` (device model §6), and
  the device carries `device.max_input_level` (below).
- **Maximum input level.** `max_input_level` is +6 dBm on the Ultra and Ultra+ (`tinySA4`) and +10 dBm on the Basic, by the model §2a
  detects: the absolute maximum at 0 dB internal attenuation (tinysa.org wiki TinySA4.Comparison and TinySA4.Specification; the
  tinySA user manual), used at every attenuation as the conservative value.
- The device reports no LNA state, no spur-removal state and no auto state: `lna` and `spur` print only their usage, and
  `rbw` and `attenuate` print the resolved value in auto and in manual alike. The plugin reports the last value it wrote
  for `preamp` and `spur_removal`, and holds no value for `rbw.auto` and `attenuation.auto` until a write sets them (§2b).
  The same holds for `trigger`, `lna2`, `agc`, `avoid` and `ultra` (usage only, bench 2026-12-14, §2): the plugin holds
  the last value it wrote. `ext_gain` and `calc 1` do print their value (§2).
- A command sent while a zero-span scan waits for its trigger is answered seconds later and ends the wait, flushing the
  aborted scan's `{}` (§2b); `read`, `write` and `run` discard the waiting scan instead of finishing it.
- `sweep` without arguments printed `0 900000000 450` while `frequencies` listed 432.92–434.92 MHz on the bench unit. The
  plugin uses its own window for the scans (§2b), so this does not affect frames. The display follows `sweep start/stop` and
  the window survives close and reopen: the open `sweep` of `ATinySaRunsInARunnerForSixtySeconds.jsonl` printed the window a
  previous session left — `100000000 100000000 450` in the trigger-wait re-recording (the zero span the trigger wait test left) and
  `90000000 110000000 450` in the frame-interval recording, just after the frame-interval test's window write (bench unit).
- RBW filter shape is not documented; the plugin reports `spectrum.enbw_ratio` 1.065 (Gaussian) and says so in the
  parameter description.

## 4. Schema

The table lists the plugin's schema; commands are shown as sent. The schema holds what the current mode has (device
model §3); a mode not yet known (after the open) reads as the analyzer. `mode`, `calibration.output`, `max_input_level`,
`battery` and `status` exist in both modes. The `generator.*` rows exist in the generator mode only; every other row, the
action `single_sweep` and the stream `spectrum` exist in the analyzer mode only; `screen.capture` exists in both. A write is checked against the current
schema (device model §4.2: `unknown parameter`, `read-only`, …), a rejected entry carries the value held, and an action
the mode does not have is `invalid_argument`. Rows whose Status is *later* are not yet implemented;
they stay listed so coverage is visible. The schema declares the groups `sweep`, `amplitude` and `setup` — group ids in
the web UI's chip vocabulary (doc/webui.md#screens): `sweep.points` names the device's sweep settings, `ext_gain`, `lna2`
and `agc` the LEVEL menu's gain controls (Amplitude), and `spur`, `battery`, `status`, `avoid` and `ultra` the CONFIG
menu's items (Setup). The parameter order stays as it is: `read({})` issues the device's commands in schema order and the
replay recordings (`tests/data/`) encode that order, so a reorder would break them; the chips' contents follow the schema
order within a chip.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (low input); `generator` (low output) | rw | yes | `device.mode` | no value until the plugin knows it — the device prints none (§2b); a write sends `mode low input` / `mode low output`, answers the plugin copy; a switch between the modes reports `schema_changed` (device model §5); the high input is not offered: the bench Ultra rejects `mode high input` and `mode input` is the low input (§2), the Basic's high input is unverified (no Basic on the bench) | |
| `sweep.start`, `sweep.stop` | real, Hz | model range (§2a) | rw | yes | `spectrum.start`/`stop` | plugin copy / `sweep start <f>`, `sweep stop <f>` | |
| `sweep.center`, `sweep.span` | real, Hz | center: the model range; span: 0 to the model's width | rw | yes | `spectrum.center`/`span` | derived; a write sets start and stop | |
| `sweep.points` | integer | 2 to the model's points (§2a) | rw | yes | `spectrum.points` | plugin copy, `scanraw` argument | |
| `rbw`, `rbw.auto` | real, Hz; boolean | `allowed` from §2a | rw | yes | `spectrum.rbw` | `rbw` (the resolved value in auto and manual alike) / `rbw <kHz>`, `rbw auto`; `rbw.auto` holds no value until a write (§3) | |
| `attenuation`, `attenuation.auto` | real, dB; bool | 0–31, step 1 | rw | yes | `spectrum.attenuation` | `attenuate` / `attenuate <n>`, `attenuate auto`; `attenuation.auto` holds no value until a write (§3) | |
| `sweep_time` | real, s | 0.003–60 | rw | yes | `spectrum.sweep_time` | `sweeptime` / `sweeptime <s>`; in zero span it shapes the frame's `x` (§2b) | |
| `preamp` | boolean | | rw | yes | `spectrum.preamp` | — / `lna on`, `lna off`; no value until a write (§3) | |
| `spur_removal` | choice | off, on, auto | rw | yes | | — / `spur off`, `spur on`, `spur auto`; no value until a write (§3) | |
| `ref_level` | real, dBm | | rw | no | `spectrum.ref_level` | `trace` / `trace reflevel <dBm>` | |
| `display.range` | real, dB | 5–200, coerced to the nearest limit outside (device model §4.2); the device rounds the written scale up to its ladder {0.5, 1, 2, 5, 10, 20} dB/div and clamps it at 20 (§2), so read-backs land on 5, 10, 20, 50, 100, 200 | rw | no | `spectrum.display_range` | `trace`, read as the scale × 10 divisions / `trace scale <range / 10>` | |
| `trace[1].mode` | choice | off, minh, maxh, maxd, aver4, aver16, aver, quasi, log, lin | rw | yes | no tag: the mode does not reach the scanned levels, so nothing may treat them as held or averaged | `calc 1` (the usage line and the current mode in caps) / `calc 1 <m>`; the device's display mode — `scanraw` output is unaffected (bench 2026-12-14, §2); no value until the first read or a write (§2c) | |
| `enbw_ratio` | real | 1.065 | r | no | `spectrum.enbw_ratio` | constant | |
| `max_input_level` | real, dBm | 6 (Ultra, Ultra+), 10 (Basic); §3 | r | no | `device.max_input_level` | the model's constant | |
| `battery` | real, V | | r | no | | `vbat` (mV) | |
| `status` | text | | r | no | | `status` | |
| `continuous` | boolean | default true | rw | no | `spectrum.continuous` | plugin copy; false: `acquire` scans only when armed | |
| action `single_sweep` | | | | | `spectrum.single_sweep` | arms one scan; an error in the generator mode | |
| stream `spectrum` | trace, channel `trace[1]` dBm vs Hz | | | | | `scanraw <start> <stop> <points>` | |
| `ext_gain` | real, dB | −100–100, step 0; a written value outside is `coerced` to the nearest limit (the device takes any number and reports it back, §2) | rw | yes | | `ext_gain` (the usage line and the value) / `ext_gain <dB>`; the device applies it to the measured levels (§2), so the frames and the provenance carry it; no value until the first read of the id or a write — the open reads neither (§2c) | |
| `lna2` | choice | `auto`, `0`–`7` (the firmware's ladder; it silently takes more, §2 — the plugin offers the ladder) | rw | yes | | — (the device prints none, §2) / `lna2 <v>`; no value until a write (§3); `lna2 0` ≈ +32 dB on the levels (measured) | |
| `agc` | choice | `auto`, `0`–`7` (as `lna2`) | rw | yes | | — / `agc <v>`; no value until a write (§3); `agc 7` ≈ +23 dB (measured) | |
| `avoid` | choice | `off`, `on`, `auto` (the device's spur-avoid command; `dump` is not offered — it prints nothing, §2) | rw | yes | | — / `avoid <v>`; no value until a write (§3); the purpose is unverified | |
| `ultra` | choice | `off`, `on`, `auto` (`start` is rejected by the firmware and `harm {freq}` is not offered — the purpose is unverified, §2) | rw | yes | | — / `ultra <v>`; no value until a write (§3) | |
| `repeat` | integer | 1–10000 | rw | yes | | — / `repeat <n>`, then a `sweeptime` read-back; no value until a write, and after a mode write | |
| `direct` | boolean | Ultra only | rw | yes | | — / `direct on`, `direct off`; no value until a write | |
| `direct.start`, `direct.stop` | real, Hz | the model's range; shown while `direct` is on; Ultra only | rw | yes | | — / `direct start <f>`, `direct stop <f>`; no value until a write | |
| `trigger.mode` | choice | `auto`, `normal`, `single` — the shared ids and `tag_value`s of device model §5 Trigger | rw | yes | `spectrum.trigger` | — (the device prints none, §2) / `trigger auto\|normal\|single`; no value until a write; with `normal`/`single` a zero-span scan waits for its trigger and `acquire` reports `busy_until(max, "waiting for trigger")` (§2b); a span scan ignores it (§2b) | |
| `trigger.level` | real, dBm | no range: the device takes any number (§2) | rw | yes | `spectrum.trigger` | — / `trigger <dBm>`; no value until a write; the threshold of the zero-span trigger (§2b) | |
| `marker[n].*` | | | rw | no | | `marker` | later |
| `generator.frequency`, `generator.level`, `generator.output` | real Hz; real dBm; boolean | frequency: 0.1–900 MHz (ZS407) / 0.1–800 MHz (other Ultra) / 0.1–350 MHz (Basic); level: as the device prints it (−76 to −6 dBm on the bench unit), else −115 to −19 dBm (Ultra) / −76 to −7 dBm (Basic) | rw | yes | `generator.frequency`, `generator.level`, `generator.output` | `freq <f>`, `level <dBm>`, `output on`/`output off`; the device reports none of them, so the plugin answers what it wrote; a switch-on whose reply does not come is followed by `output off` | |
| `generator.modulation` | choice | `off`, `am`, `fm` (Ultra), `burst` when the firmware lists it; `off`, `am`, `nfm`, `wfm` (Basic) | rw | yes | | — / `modulation <word>` | |
| `generator.modulation.frequency` | real, Hz | 50–6000, whole | rw | yes | | — / `modulation freq <f>` | |
| `generator.modulation.depth`, `.deviation` | real, %; real, Hz | 0–100; 100 Hz–100 kHz (the plugin's bound), whole; Ultra only | rw | yes | | — / `modulation depth <n>`, `modulation deviation <n>` | |
| `generator.modulation.ctcss` | boolean | shown with `fm`, when the firmware lists it | rw | yes | | `modulation ctcss` / `modulation ctcss on\|off` | |
| `generator.modulation.period`, `.on_time` | real, s | 2 µs–89 s; 1 µs to 1 µs inside the period (coerced); shown with `burst` | rw | yes | | — / `modulation period <s>`, `modulation ontime <s>` | |
| `generator.modulation.count` | integer | 0 (without end)–65535; shown with `burst` | rw | yes | | — / `modulation count <n>` | |
| action `generator.burst_trigger` | | in the schema while the modulation is `burst` | | | | `modulation trigger` | |
| action `screen.capture` | result `screen.png`: bytes | a PNG of the screen; both modes; the acquisition goes on after it | | | | `capture` | |
| `generator.sweep.start`, `.stop`, `.span` | real, Hz | the generator's frequency range; span from 0 | rw | yes | | `sweep` after a write / `sweep start\|stop\|span <f>`; no value until a write; the analyzer's window stays | |
| `generator.sweep.time` | real, s | 0.003–60 | rw | yes | | `sweeptime` / `sweeptime <s>`; the same device value as the analyzer's `sweep_time` | |
| `generator.level_change` | real, dB | −90–90 | rw | yes | | — / `levelchange <dB>`, the level's change over the sweep | |
| `measurement` | choice | `off`, `channel_power` | rw | yes | | — / `measure channel_power <middle of the window> <width>`, `measure off` followed by the window; switching on reads `rbw`, `attenuate`, `sweeptime`, `trace` back; a window write sends `measure` again; no value until a write | |
| `measurement.channel_width` | real, Hz | 100 to a third of the model's top; default 200 kHz | rw | no | | plugin copy, the `measure` argument | |
| `measurement.lower_power`, `.channel_power`, `.upper_power` | real, dBm | | r | no | | `waitscan 1`, `channel`, `resume` once per read; no value while off | |
| `calibration.output` | choice, MHz | `off`, `30`, `15`, `10`, `4`, `3`, `2`, `1` | rw | yes | | — / `caloutput <v>`; an RF output, offered in both modes; no value until a write (unknown, not off) | |
| `line` (display line), `text`, `remark`, `color` | | | w | no | | | later |

A switch-on of `generator.output` whose reply is lost is followed by `output off`; when that gets no reply either, the value reads on.
`calibration.output` follows the same rule with `caloutput off`; a lost reply to `off` leaves the value as it was. The
generator's settings read no value until written, and again after a mode write. The groups `generator` and, for the ids
without a tag, their group place these in the web UI's Generator chip. No setting sends `output on` or a `caloutput`
frequency; only the two output entries do.

Every later row stays in this table until implemented.

## 5. Tests

- `plugins/tinysa/tests/` holds `ut_tinysa.cpp`, `hw_tinysa.cpp` and `conformance.cpp` (the SDK's suite, label `conformance`).
- Unit tests replay recordings in `plugins/tinysa/tests/data/`. `ATinySaWritesAndReadsBackTheDisplayValues` writes
  `ref_level` −30 and `display.range` 80, reads back −30 and 100 (the device rounds the scale 8 up to 10, §2), restores
  what it read at the start and reads the restored values back; `ATinySaCoercesAWindowWithStartAboveStop` writes
  `sweep.start` above `sweep.stop` and `sweep.stop` below `sweep.start`, both `coerced` onto the written edge with span 0
  (§2b), and restores the window. Both have recordings: the display writes and the coerced window writes replay on them
  in the unit tests, and the `trace` parse itself is a pure-function test. `ATinySaZeroSpanScanHasATimeAxis` replays
  the zero-span session of the same name: the frame's `x` is `Grid{0, 0.2, 50}` in `s` and the provenance carries the
  sweep's settings (§2b). `ATinySaCoercesAPointCountOutsideItsRange`
  writes `sweep.points` above the model's maximum: the result is `coerced` with the limit applied and no device
  command is sent; the window, attenuation, sweep-time and display-range coercions need device answers no recording holds
  (device model §4.2). `ATinySaWindowWriteInRbwAutoReportsTheRecomputedRbwAndSweepTime` and
  `ATinySaRbwWriteReportsTheRecomputedSweepTime` replay the session
  `ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime` records: the narrow window write in RBW auto reports the
  `rbw` and `sweep_time` the device recomputed in `changed`, the `rbw` write reports the new `sweep_time` (§2b). Every
  file in `tests/data/` is recorded by its
  hardware test with the open sequence that reads `trace`, and the `quiet`-line edits are applied to those files. The scan-bearing recordings
  (`ATinySaSweepsTheFmBand`, `ATinySaScansOnceWhenArmed`, `ATinySaScanLongerThanTenSecondsReportsBusy`,
  `ATinySaRunsInARunnerForSixtySeconds`) are `scanraw` sessions, and the `quiet`-line edits hang on them.
  `ATinySaDrainsPendingInputAtOpen` runs on a fake stream: pending garbage, then an endless binary stream that stops at the
  first `\r`; the open succeeds.
- `ATinySaOpenSendsNoResetCommand` opens `ATinySaOpens` through a spy stream and asserts the open's writes are exactly
  the classified sequence (§2b) — the sync `\r`, `version`, `info`, `sweep` and the six value queries — every one a read, with
  no `output off`, `mode low input`, `rbw auto`, `attenuate auto`, `lna off`, `spur auto` or `resume`.
  `ATinySaAcquireSendsTheModeOnce` opens, writes the session's window, acquires one frame and asserts the acquisition sent
  `mode low input` exactly once and one `scanraw` (§2b). `ATinySaGeneratorModeWrites` runs on a scripted stream: a
  generator entry written in the analyzer mode is rejected without a device command,
  the mode write sends `mode low output` and reports the schema change (device model §5), the three entries then reach the
  device, and a level above the range is coerced to its limit (device model §4.2). The further generator settings, the
  calibration output, channel power and the absence of a switch-on from every other entry, the mode change and the close
  run on the same scripted stream (`ATinySaGeneratorSettingsSendTheirCommands`,
  `ATinySaCalibrationOutputIsUnknownUntilWritten`, `ATinySaLostCalibrationSwitchOnSendsOff`,
  `ATinySaUsageReplyRejectsTheSetting`, `ATinySaSettingsAndTheModeSwitchNoOutputOn`,
  `ATinySaChannelPowerIsReadAfterOneSweepOfTheDevice`); `ATinySaMeasuresChannelPower` replays the bench session of channel
  power.
- Scripted tests shorten the waits through `TinySaOptions` (`command_timeout`, default 2 s; `vbat_every`, default 10 s;
  `scan_limit`, default 10 min). `ATinySaSchemaHoldsOnlyWhatItsModeHas`, `ATinySaRejectedEntryCarriesTheHeldValue`,
  `ATinySaWindowFollowsTheModeWrittenBeforeIt`, `ATinySaReadOfTheGeneratorSweepTimeAsksTheDevice` and
  `ATinySaPollInTheGeneratorModeReportsTheBatteryAlone` check the per-mode
  schema (§4) and the write rules (§2b).
- `ATinySaOpenReadsTheUnreportedStatesAsNoValue` reads every value after open: the values the device reports (window, `rbw`,
  `attenuation`, `sweep_time`, `ref_level`, `display.range`, `battery`, `status`) hold what the open read, and `rbw.auto`,
  `attenuation.auto`, `preamp` and `spur_removal` hold no value (§3); `trigger.mode`, `trigger.level`,
  `lna2`, `agc`, `avoid` and `ultra` hold no value either (§3), while `ext_gain` and `trace[1].mode` — which the open
  reads neither (§2c) — hold what this read queried (§2).
- `ATinySaWritesAndReadsBackTheControlSettings` (hardware, records its session) writes every setting — `ext_gain`
  5, then 150 (coerced to 100 and read back), `lna2` 3 and `auto`, `agc` 2 and `auto`, `avoid` on and `auto`, `ultra`
  on and `off`, `trace[1].mode` `maxh` (read back) and `off`, `trigger.level` −30, `trigger.mode` `normal` and `auto` —
  and reads each back. It records every value it finds at its start and the fixture's `restore_settings` write them back
  in its teardown, also after a failed assertion or a skip (`ext_gain` matters: the device applies it to the measured
  levels, §2, and a leftover 100 would shift every later scan by −100 dB). The unit tests replay it one setting each
  (`ATinySaWritesAndReadsBackExtGain`, `...Lna2`, `...Agc`, `...Avoid`, `...Ultra`, `...CalcMode`,
  `...TriggerModeAndLevel`).
  `ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait` (hardware, records its session) writes a zero-span window (100 MHz),
  `trigger.level` 60 (above every level the antenna can bring) and `trigger.mode` `normal`, and watches through a
  `DeviceRunner`: (1) the busy event "waiting for trigger" with no end and no frame; (2) while the device still waits,
  the write of `trigger.mode` `auto` through the runner — the runner pauses the `acquire`, the write discards the
  waiting scan (§2b), `trigger auto` reaches the device, which answers it seconds later (its echo and the prompt; the
  aborted scan's flush rode the next `scanraw`'s output in this recording), and the write applies without a frame from
  the discarded scan; (3) `trigger.mode` `normal` again and a second watch: busy
  again; (4) the close during that wait returns within 200 ms; (5) the reopen and `trigger.mode` back to `auto`. The
  window, RBW, attenuation and sweep time it found, and `trigger.mode` `auto`, go into the fixture's
  `restore_settings`, so the teardown writes them back also after a failed assertion or a skip — a device left in
  `normal` would wait for its trigger under every later zero-span test, and the device reports no trigger state, so the
  restore writes `auto` rather than a found value. Its recording replays with no quiet lines: the device prints nothing
  for the waiting zero-span `scanraw`, so the replay's reads time out and the scan runs past the 2 s threshold on its
  own. It replays as `ATinySaZeroSpanTriggerWaitReportsWaitingForTrigger` (the `Progress` records
  `busy_until(max, "waiting for trigger")` and no frame),
  `ATinySaWriteDuringAZeroSpanTriggerWaitDiscardsThePendingScan` (the recorded write of step 2: the waiting scan is
  discarded without a pending frame and the write's command is answered),
  `ATinySaCloseDuringAZeroSpanTriggerWaitReturnsAtOnce` (the close ends the `acquire` with `Code::cancelled` at once)
  and `AParseScanrawIgnoresBytesBeforeTheDataBlock` (the pure function takes the block by its length; it needs no
  recording). Three more need no new recording: `ATinySaStripsTheFlushedEmptyBlockFromAReply` (a scripted
  stream whose version, info and sweep replies carry the `{}` ahead of a value or on its own line; the open parses them
  all as usual), `ATinySaRejectsTheControlWritesWithoutSendingAnything` (a wrong type, an unknown choice and a non-finite
  number are rejected client-side with their messages and send nothing) and `ATinySaTheControlParametersCarryTheirTags`
  (the two trigger parameters carry `spectrum.trigger`, the other six no tag).
  `ATinySaZeroSpanVideoTriggerAtTheNoiseLevelFiresAtOnce` (below) replays nothing: it measures.
- Hardware tests open `<address>?record=$RFBENCH_RECORD_DIR/<test>.jsonl` when `RFBENCH_RECORD_DIR` is set; the unit-test
  recordings in `tests/data/` are copies of these files, edited only by adding `quiet` lines and the `rbw`, `attenuate` and `sweeptime` exchanges behind a mode command (copied from the session's last reply to each before that point). The fixture's teardown closes
  the device and runs `open_tinysa` once more (its open changes nothing, §2b). `ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen`
  sets RBW 30 kHz and attenuation 10 dB through the plugin, closes, opens again and reads them back as the device's
  (§2b): the open resets neither. `ATinySaKeepsTheRbwAndAttenuationAndTheOpenChangesNothing` records that reopen and
  asserts every write of it is one of the open's reads (§2b).
- Tests of a scan in progress insert `{"dir":"quiet"}` lines before the scan's output in a copy of a recording; each makes
  one 50 ms read time out. The pending-frame tests (`write`/`read` during a scan) let `Progress` return `pause` at the
  6th stop check, mid-scan-2 (checks 1–3 are scan 1, check 4 sends scan 2); the busy-reporting test inserts them through the whole scan and pauses only once the frame has arrived, since
  pausing at the first would end the very scan whose busy extensions it checks.
- Hardware tests (`rfbench_hw_tinysa`): the basic tier carries the label `hardware` and needs only the tinySA attached;
  the advanced tests `ATinySaSweepsTheFmBand` and `ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak` carry
  `hardware_rf` and run only when `RFBENCH_RF_SETUP` names the setup `tinysa_antenna` (an antenna on the RF port
  receives the FM band 88–108 MHz; the zero-span test expects a station there and skips when the band shows none).
- `ATinySaZeroSpanVideoTriggerAtTheNoiseLevelFiresAtOnce`: at 100 MHz, zero span and 31 dB attenuation one free-running scan
  gives the median of the device's own noise; with `trigger.level` there and `trigger.mode` `normal` the frame must come
  within 10 s (§2b). The fixture's teardown restores what it found, also after a failed assertion.
- `ATinySaFrameIntervalIsWithinTenPercentOfItsSweep` (90–110 MHz, 450 points, sweep time 0.2 s): one bare `scanraw` is
  measured through the plugin's stream first, then 10 frames in a `DeviceRunner`; the mean frame interval is at most
  1.1 × that time (§2c).

### Hardware tests

The basic tier (label `hardware`) needs only the tinySA attached; a run whose tinySA is not found skips with a message
naming it. The advanced tier (label `hardware_rf`) needs the setup `tinysa_antenna` and skips unless `RFBENCH_RF_SETUP`
names it ([bench rules](../development/hardware_bench.md)).

| Test | Tier |
| --- | --- |
| `ATinySaIsDiscovered` | basic |
| `ATinySaOpens` | basic |
| `ATinySaReadsBackAttenuationAndRbw` | basic |
| `ATinySaSweepsTheFmBand` | `hardware_rf`, `tinysa_antenna` (an antenna on the RF port) |
| `ATinySaZeroSpanScanHasATimeAxis` | basic |
| `ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak` | `hardware_rf`, `tinysa_antenna` (an antenna on the RF port) |
| `ATinySaScanLongerThanTenSecondsReportsBusy` | basic |
| `ATinySaScansOnceWhenArmed` | basic |
| `ATinySaFrameIntervalIsWithinTenPercentOfItsSweep` | basic |
| `ACloseDuringAThirtySecondScanReturnsWithin200MsAndTheNextOpenWaits` | basic |
| `ATinySaRunsInARunnerForSixtySeconds` | basic, `hw_long` |
| `ATinySaWritesAndReadsBackTheDisplayValues` | basic |
| `ATinySaCoercesAWindowWithStartAboveStop` | basic |
| `ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime` | basic |
| `ATinySaKeepsTheRbwAndAttenuationAcrossACloseAndOpen` | basic |
| `ATinySaKeepsTheRbwAndAttenuationAndTheOpenChangesNothing` | basic |
| `ATinySaWritesAndReadsBackTheControlSettings` | basic |
| `ATinySaMeasuresChannelPower` | basic |
| `ATinySaGeneratesWithEverySetting` | basic; ends with every output off |
| `ATinySaGeneratesBurstsAndACtcssTone` | basic; ends with every output off |
| `ATinySaCapturesItsScreenAndKeepsScanning` | basic; with `RFBENCH_RECORD_DIR` it writes `screen.png` there |
| `ATinySaAveragesSamplesPerPointAndSwitchesTheDirectPath` | basic |
| `ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait` | basic |
| `ATinySaZeroSpanVideoTriggerAtTheNoiseLevelFiresAtOnce` | basic |
