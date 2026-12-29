# Plugin `tinysa`: tinySA Basic and Ultra

## 1. Identity and connection

- USB CDC serial: USB ID `0483:5740` or `1781:0a44` **and** product string starting with `tinySA` (`tinySA` Basic, `tinySA4`
  Ultra). `0483:5740` is the generic STM32 virtual COM port (NanoVNA, development boards) with the USB serial `400` on every
  unit, so no serial is reported for it; newer firmware enumerates as `1781:0a44` with a unit serial.
- Discovery lists every port with this identity and opens none. A configured `tinysa:<path>` is listed under that address when
  the path, symlinks resolved, is such a port.
- Address `tinysa:<tty path>`, `?record=<file>` records the session. 115200 baud (ignored by CDC).

## 2. Shell protocol

- A command ends with `\r`. The device echoes it, prints lines ending `\r\n`, then the prompt `ch> `.
- **Frequencies are integers** (`scanraw 90000000 ...`): the firmware reads `90e6` as 90 Hz. Numbers are sent as plain
  decimals, never `e` notation.
- An unknown command prints `?`; a command without arguments prints `usage: ...` and often the current value on the next line
  (`rbw` -> `usage: rbw 0.2..850|auto`, `10kHz`).
- One command at a time: the device reads nothing while a command runs. The plugin waits 2 s for the prompt (sweeps excepted).
- A reply belongs to the command whose echo it carries; a reply without it is the late reply of an earlier command and is
  skipped. An aborted scan's `{}` may stand in front of a reply (section 2b).
- `version` gives firmware and hardware lines; the first line of `info` is the model. `sweeptime` prints milliseconds below 1 s
  and seconds above (` 500ms`, `23.31s`); a written time below the span's minimum is raised.
- `trace` prints `1: dBm -20.000000000 10.000000000` per trace: unit, reference level (top of screen), dB per division.
  `trace reflevel` takes any value; `trace scale` rounds up to {0.5, 1, 2, 5, 10, 20} and clamps at 20. `trace store`, `clear`,
  `subtract` and unit changes are not used. Each command costs about 120 ms.
- `scan` prints -100 dBm as `-:.000000e+01`; `scanraw`, which the plugin uses, does not.

### Command behaviour

| Command | Behaviour |
| --- | --- |
| `trigger auto\|normal\|single`, `trigger <dBm>` | accepted silently, never reported; `trigger external` is rejected by the firmware |
| `ext_gain <dB>` | readable; not clamped by the device; applied to measured levels (+10 shifts every `scanraw` level -10 dB) |
| `lna2 0..7\|auto`, `agc 0..7\|auto` | silent, never reported, bad values accepted too; `lna2 0` raises levels about 32 dB, `agc 7` about 23 dB |
| `ultra off\|on\|auto\|harm <f>`, `avoid auto\|off\|on` | silent, never reported; purpose of `ultra` unknown; `ultra start` is rejected; `avoid` is the spur-avoid command |
| `calc 1 <mode>` | readable; modes off, minh, maxh, maxd, aver4, aver16, aver, quasi, log, lin. The display's mode: `scanraw` is unaffected |
| `mode low input`, `mode input` | the low input; `mode high input` is rejected on the Ultra |
| `capture` | the screen row by row, RGB565 high byte first (480x320 on the Ultra, 307200 bytes, 0.4 s; 320x240 on Basic unverified); binary may contain the prompt bytes, so read by length |
| `repeat <n>` | 1..10000 readings averaged per point (spread 2.8 to 0.7 dB at 16, scan time grows with n). **`repeat` alone sets 1** and is never sent |
| `direct on\|off`, `direct start\|stop <Hz>` | inside the direct band (965-985 MHz by default) the input bypasses the first mixer |

### Generator and calibration output

- `mode low output` emits nothing until `output on`; it sets 10 MHz and a 2 s sweep time. `output off` or `mode low input` ends
  the emission. A mode change resets the generator's settings; back in analyzer mode the window is 0-900 MHz, RBW 850 kHz,
  attenuation 0 dB.
- `level` without a number prints `usage: level -76..-6`; the plugin takes the range from it (above -17 dBm the output does not
  change).
- `modulation off|am|fm|...`; Basic offers `off am nfm wfm`. `modulation freq <Hz>` whole Hz, 50-6000. `modulation burst`,
  `period <s>` (2 us-89 s), `ontime <s>`, `count <n>` (0 = endless; else wait for `modulation trigger`): accepted silently, not
  read back. `modulation ctcss on|off` (FM below 255 Hz; `ctcss` alone prints the state, the device stores it). `depth` and
  `deviation` accept absurd values silently. The bare `modulation` usage line tells whether `burst` and `ctcss` exist.
- `levelchange <dB>` -90..90; `sweep start|stop|span` and `sweeptime` are the generator's sweep in this mode; `caloutput
  off|30|15|10|4|3|2|1` (MHz) works in both modes and prints no state; `output on|off` only. A `usage:` answer rejects a
  setting. There is no high output.

### Channel power

`measure channel_power <center> <width>` sets the window to three widths and changes RBW, attenuation (0 dB), sweep time and
reference level. `channel` prints `channel[1..3] : <dBm>` (lower, main, upper); the values update only on the device's own
sweep (`waitscan 1` runs one and leaves it paused; `resume`). `measure off` restores nothing. The other `measure` modes show
only on the screen and are not offered.

## 2a. Models

Ultra when `version` starts with `tinySA4_`, Basic with `tinySA_`; ZS407 when `info`'s first line contains `ZS407`. Anything
else is `unsupported`.

| Model | Frequency range | Points | RBW, kHz |
| --- | --- | --- | --- |
| Ultra ZS407 | 0-7.3 GHz | 450 | 0.2, 1, 3, 10, 30, 100, 300, 600, 850 |
| other Ultra | 0-6 GHz | 450 | as above |
| Basic | 0.1-350 MHz (low input) | 290 | 3, 10, 30, 100, 300, 600 |

A written RBW becomes the nearest listed one (`coerced`). The Basic's high input is not offered.

## 2b. Open, window and acquire

**Open** checks the USB identity, drains stale input (read until 300 ms pass quiet, cap 3 s; after power-up there is a banner
and an earlier session's bytes may be pending), sends `\r`, reads to `ch> ` (a running scan makes the device deaf: waits up to
10 min with `busy_until(max, "waiting for a running scan")` after 2 s), drains again, then reads `sweep`, `version`, `info`,
`rbw`, `attenuate`, `sweeptime`, `trace`, `vbat`, `status`. **Open changes nothing**: no `output off`, no `mode low input`, no
`resume`. **Close sends nothing**, so a generator output stays on. The device reports no mode, RBW or attenuation auto state,
LNA or spur state, so `mode`, `rbw.auto`, `attenuation.auto`, `preamp` and `spur_removal` hold no value until written.

**Window.** The plugin's copy of start, stop and points is the truth (each scan passes them); `sweep start|stop` are sent only
so the display matches. A written edge outside the model range is coerced; a start above the stop moves the other edge onto the
written one (the device's own rule, span 0); a negative span rejects every window entry. Start equal to stop is zero span: the
frame's `x` is `0..sweep_time` in s. The device's zero-span sweep time is the written `sweep_time`, else its minimum; the
`scanraw` duration tracks neither. All window entries are applied first, then the rest in order (the device raises a sweep time
below the new span's minimum); a `mode` entry ahead of them goes first. In auto the device recomputes RBW from the span and
the sweep time from span and RBW, so a window, `rbw` or `rbw.auto` write reads `rbw` and `sweeptime` back once. A `read`
re-queries `rbw`, `attenuation`, `sweep_time`, `ref_level`, `display.range`, `ext_gain`, `trace[1].mode`, `battery`, `status`
(front-panel changes raise the settings sequence).

**Acquire** is one `scanraw <start> <stop> <points>` per frame (only this three-argument form; others start an endless stream).
The reply is `{`, `points` groups of three bytes (one unused, then uint16 LE; dBm = value / 32 - 174), `}`, `ch> `. The block is
located by length from the last `}`, so anything before it (a flushed `{}`) is ignored; a missing block is `device_error`.
Before the first scan the plugin sends `mode low input` once and re-reads `rbw`, `attenuate`, `sweeptime` (leaving the generator
mode resets them), and `sweep` if the open read a zero span: in generator mode it answers 10 MHz to 10 MHz, not the analyzer's window. The estimate is the last scan's duration plus 20 %, else `sweeptime` x 1.2 + 0.5 s; over 2 s it announces
`busy_until` and extends by 50 % each time. The read waits 10 min or three estimates, whichever is longer, then `timeout`.
The points of a running scan arrive 20 at a time (one USB packet), and each lot is delivered (`swept`), at most every 100 ms.
With `continuous` false or in generator mode, `acquire` only polls `vbat` (and `trace` in analyzer mode) every 10 s.

`pause`/`idle` return at once and keep the scan pending; `read`, `write` and `run` first finish it and keep the levels as the
next frame (a write that changes a setting drops it). `close` returns without reading; the next open waits for the scan's end.
The firmware under `1781:0a44` starts a new shell when the port is reopened: it answers the empty line, `version` and `info`
while the abandoned scan still prints, and `sweep` only after it. So `sweep` is asked first, with up to 10 min of patience,
and what stands before the last `}` of a reply is dropped.

**Trigger** (`trigger.mode` `normal`/`single`) gates zero-span scans only; a span scan ignores it. The scan prints nothing until
the level crosses `trigger.level`; the plugin reports `waiting for trigger` and waits without the 10 min limit. A command sent
meanwhile ends the wait (answered seconds later, with an empty `{}` flushed ahead of a reply or in the next scan), so
`read`/`write`/`run` discard such a scan. Whether `single` disarms after firing is unmeasured; the plugin treats it as `normal`.

## 2c. Commands per frame and per write

One frame is one `scanraw`. A window write is `sweep start` + `sweep stop` plus `rbw` and `sweeptime` read-backs; each other
setting is one command, plus a read-back where the device prints the value; `continuous` and `sweep.points` send nothing. An
open is nine reads. A `mode` write adds `rbw`, `attenuate`, `sweeptime` read-backs.

### Never send

| Command | Why |
| --- | --- |
| `saveconfig`, `clearconfig`, `vbat_offset <v>`, `freq_corr <v>`, `correction` with values, `leveloffset <v>`, `deviceid <v>`, `usart_cfg`, `if <f>`, `if1` | changes stored calibration or configuration |
| `reset`, `selftest`, `test`, `touchcal`, `touchtest`, `sd_delete` | reboot, self-test needing cables, touch calibration, deletes files |
| `wait` | blocks the shell and left the device unresponsive over USB |
| `scanraw` in any other form | endless binary stream; the device then answers nothing |

Presets and SD card files are not offered: they write into the instrument.

## 3. Quirks and limits

- **Deaf during a scan**: at low RBW and wide span a scan takes minutes.
- **No overload flag**: the shell reports none, so frames never carry `overload`. `max_input_level` (+6 dBm Ultra and Ultra+,
  +10 dBm Basic, the absolute maximum at 0 dB attenuation) is shown at every attenuation.
- **Peaks of its own making**: the Ultra shows spurs (seen: one point at 533.9 MHz, -70 dBm, RBW 850 kHz) that `scanraw` prints
  while the screen, which avoids them, does not. Almost every setting written brings them or takes them away. A 10 dB higher
  `attenuation` tells them apart: a spur's level rises by 10 dB, a signal at the input keeps its level.
- `sweep` can print a window that differs from what `frequencies` lists; the plugin uses its own. The window survives close and
  reopen.
- The RBW filter shape is undocumented; `spectrum.enbw_ratio` is 1.065 (assumed Gaussian).
- A lost reply to a switch-on of `generator.output` or `calibration.output` is followed by the switch-off command.

## 4. Schema

`mode`, `calibration.output`, `battery`, `status` and `screen.capture` exist in both modes; the
`generator.*` rows in generator mode only; everything else (stream `spectrum`, `single_sweep`) in analyzer mode only. A mode not
yet known reads as analyzer. The groups `sweep`, `amplitude`, `setup`, `generator` place ids without a tag in the web UI. The
order of the parameters is fixed: the replay recordings encode the order of the `read` commands.

| Id | Type, range | Commands |
| --- | --- | --- |
| `mode` | `analyzer`, `generator` | `mode low input` / `mode low output`; schema change |
| `sweep.start`, `.stop`, `.center`, `.span` | Hz, model range | `sweep start`, `sweep stop` |
| `sweep.points` | 2 to the model's points | `scanraw` argument |
| `rbw`, `rbw.auto` | allowed values (2a) | `rbw <kHz>`, `rbw auto` |
| `attenuation`, `attenuation.auto` | 0-31 dB | `attenuate` |
| `sweep_time` | 0.003-60 s | `sweeptime` |
| `preamp` | boolean | `lna on\|off` |
| `spur_removal` | off, on, auto | `spur` |
| `ref_level`, `display.range` | dBm; 5-200 dB (device rounds to 10 x its scale ladder) | `trace reflevel`, `trace scale` |
| `trace[1].mode` | the `calc 1` modes; does not affect frames, no trace-mode tag | `calc 1` |
| `ext_gain` | -100 to 100 dB, coerced | `ext_gain` |
| `lna2`, `agc` | auto, 0-7 | `lna2`, `agc` |
| `avoid`, `ultra` | off, on, auto | `avoid`, `ultra` |
| `repeat` | 1-10000 | `repeat <n>` + `sweeptime` |
| `direct`, `direct.start`, `.stop` | Ultra only | `direct` |
| `trigger.mode`, `trigger.level` | auto, normal, single; dBm, no range | `trigger` |
| `enbw_ratio`, `max_input_level` | constants | |
| `battery`, `status` | V (`vbat` mV); run state text | `vbat`, `status` |
| `continuous`, action `single_sweep` | | plugin only |
| `generator.frequency`, `.level`, `.output` | 0.1-900 MHz (ZS407), 800 MHz (other Ultra), 350 MHz (Basic); level from `level` usage, else -115..-19 (Ultra) / -76..-7 (Basic) | `freq`, `level`, `output` |
| `generator.modulation`, `.frequency`, `.depth`, `.deviation`, `.ctcss` | 50-6000 Hz; 0-100 %; 100 Hz-100 kHz (depth/deviation Ultra only) | `modulation ...` |
| `generator.modulation.period`, `.on_time`, `.count`, action `generator.burst_trigger` | shown with `burst` | `modulation period\|ontime\|count\|trigger` |
| `generator.sweep.start`, `.stop`, `.span`, `.time`, `generator.level_change` | Hz; 0.003-60 s; -90 to 90 dB | `sweep`, `sweeptime`, `levelchange` |
| `measurement`, `measurement.channel_width`, `.lower_power`, `.channel_power`, `.upper_power` | off, channel_power; default 200 kHz | `measure`, `waitscan 1`, `channel`, `resume` |
| `calibration.output` | off, 30..1 MHz (an RF output) | `caloutput` |
| action `screen.capture` | PNG of the screen | `capture` |

Generator settings, `calibration.output` and the values the device does not print hold what the plugin wrote, and no value
until written. No setting other than the output entries sends `output on` or a `caloutput` frequency.

## 5. Tests

- `plugins/tinysa/tests/`: `ut_tinysa.cpp` replays recordings in `tests/data/`, `hw_tinysa.cpp`, `conformance.cpp`.
- Recordings are copies of the files the hardware tests write under `RFBENCH_RECORD_DIR`. The only edits allowed: added
  `{"dir":"quiet"}` lines (each makes one 50 ms read time out, for tests of a scan in progress) and `rbw`, `attenuate`,
  `sweeptime` exchanges behind a mode command, copied from the session's last reply.
- Hardware tests (`rfbench_hw_tinysa`, label `hardware`) need only the tinySA; `ATinySaSweepsTheFmBand` and
  `ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak` (`hardware_rf`) need the setup `tinysa_antenna`
  ([bench rules](../development/hardware_bench.md)). Tests restore what they changed; leftovers matter, as `ext_gain` shifts
  every later level and `trigger.mode` `normal` stalls every later zero-span test.
