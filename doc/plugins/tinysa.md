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
- Bench unit: tinySA ULTRA+ ZS407, firmware `tinySA4_v1.4-200-g26fc821`, hardware V0.5.4 (MAX2871). `version` prints the
  firmware and hardware lines; the first line of `info` is the model (`tinySA ULTRA+ ZS407`).

## 2. Shell protocol

- A command is a line ending with `\r`. The device echoes the command, prints its output lines ending with `\r\n`, then the
  prompt `ch> `.
- An unknown command prints `?`. A command without its arguments prints `usage: ...` and, for many, the current value on the
  next line (`rbw` → `usage: rbw 0.2..850|auto` then `10kHz`).
- The device processes one command at a time and reads nothing while a command runs.
- Levels of −100 dBm are printed as `-:.000000e+01`; read them as −100.
- The plugin waits at most 2 s for the prompt after a command (scan excepted, §3).
- Known replies (bench unit, between the echo and `ch> `): `version` → `tinySA4_v1.4-200-g26fc821` / `HW Version:V0.5.4
  max2871`; `info` → `tinySA ULTRA+ ZS407` then copyright and version lines; `rbw` → `usage: rbw 0.2..850|auto` / `30kHz`
  (unit Hz, kHz or MHz); `attenuate` → `usage: attenuate 0..31|auto` / `   0`; `vbat` → `4248 mV`; `sweep` →
  `85957684 105957684 450`; `sweeptime` → `usage: sweeptime 0.003..60` / ` 500ms` (recorded P3: milliseconds below 1 s, seconds at
  or above 1 s (` 500ms`, `    2s`, `   30s`, `23.31s`); a written time below the span's minimum is raised and prints the
  raised value: `sweeptime 0.5` at 88–108 MHz with RBW 10 kHz read back `4.159s`); `status` →
  `Resumed` (recorded P3, while the device runs).

## 2a. Models

Model rule: Ultra when the first line of `version` starts with `tinySA4_`, Basic when it starts with `tinySA_`; among
Ultras, ZS407 when the first line of `info` contains `ZS407`. Any other reply is `Error{Code::unsupported}` naming it.

| Model | Frequency range | Points | RBW values, kHz |
| --- | --- | --- | --- |
| Ultra ZS407 (`info` `tinySA ULTRA+ ZS407`) | 0–7.3 GHz | 450 | 0.2, 1, 3, 10, 30, 100, 300, 600, 850 |
| other Ultra | 0–6 GHz | 450 | as above |
| Basic | 0.1–350 MHz (low input) | 290 | 3, 10, 30, 100, 300, 600 |

The RBW values are the plugin's `allowed` list; the device rounds other values. Ranges are those of the low input; the
plugin does not offer the Basic's high input in P3.

## 2b. Open and acquire

`Driver::open` first looks the tty up in `list_usb_serial_ports()` and returns `Error{Code::unsupported}` unless it matches
§1. `open_tinysa` starts at the stale-input sync (§3), then sends in this order: `version`, `info`, `output off`, `mode low input`, `rbw auto`,
`attenuate auto`, `lna off`, `spur auto`, `resume`, `sweep` (prints `<start> <stop> <points>`) for the window, and `rbw`,
`attenuate`, `sweeptime`, `vbat`, `status` for the values. `Schema::device_label` is the first line of `info` and the
firmware version, e.g. `tinySA ULTRA+ ZS407 (tinySA4_v1.4-200-g26fc821)`. After open the plugin's copy of start, stop, points, RBW mode and every value it sent is the source
of truth; `sweep start/stop` are sent on writes so that the device display matches, but each scan passes the window
explicitly. A write whose window would end outside the model range or with start ≥ stop rejects every window entry
(`sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span`) of that write and sends no window command.

Acquire repeats `scan <start> <stop> <points> 2` (once per `single_sweep` when `continuous` is false; while stopped,
`acquire` sends `vbat` when 10 s have passed since the last one, reports it with `changed` when it differs, and returns): the device sweeps, then prints `points` lines, each the level in dBm (`%e`,
`-:.` for −100) followed by a space, a second number and a space (`-9.825000e+01 0.000000000 `), then `ch> `; the plugin
reads the first field. The estimate is the duration of the last scan with the same settings sequence plus 20 %; before that scan it is the
plugin's copy of the device's `sweeptime` (which the device raises to what the span and RBW need) × 1.2 + 0.5 s. Bench
unit: `sweeptime` 23.31 s took 27.5 s, 2 s took 2.19 s, 462 ms took 0.45–0.57 s, and 4.159 s at 88–108 MHz took 8.3 s
(recorded P3; the extensions cover that one). When it exceeds 2 s the plugin calls
`busy_until(now + estimate)` before `scan`; when a scan runs past `now + max(estimate, 2 s)` the plugin calls `busy_until`
with 50 % more, and again each time. The read waits up to 10 min; then the plugin returns `Error{Code::timeout}`. When the output of a scan for which
`busy_until` was called has been read, the plugin calls `not_busy` unless it sends the next scan with `busy_until` at once.

The scan output is read with `read_until("ch> ", 50 ms)` in a loop; partial input stays in the stream. Between slices the
plugin checks `stop_requested()` and extends `busy_until` when needed. On `pause` or `idle`, `acquire` returns at once and the
plugin remembers the scan as pending (its expected end and settings sequence). `read`, `write` and `run` first finish a
pending scan: they call `busy_until` with the remembered end, read the output up to the prompt, and keep the levels as a
pending frame, which the next `acquire` delivers before starting a new scan; a write that changes a `shapes_data` value
drops it. On `close` the plugin returns at once and the destructor does not read; the next open's stale-input sync waits for
the scan's end (up to 10 min) and calls `busy_until(time_point::max(), "waiting for a running scan")` on the open `Progress`
after 2 s without a prompt.

Commands of the bench unit (`help`):
`freq time dac nf saveconfig clearconfig zero sweep pause restart resume wait repeat status caloutput save recall trace
trigger marker line usart_cfg vbat_offset color if if1 lna2 agc actual_freq freq_corr attenuate level sweeptime leveloffset
levelchange modulation rbw mode spur avoid lna direct ultra load ext_gain output deviceid correction calc menu text remark`;
other: `version reset data frequencies scan hop scanraw abort test touchcal touchtest usart capture refresh touch release
vbat help info selftest sd_list sd_read sd_delete threads`.

### Never send

| Command | Why |
| --- | --- |
| `saveconfig`, `clearconfig`, `vbat_offset <v>`, `freq_corr <v>`, `correction ...` with values, `leveloffset ... <v>`, `deviceid <v>`, `usart_cfg`, `if <f>`, `if1` | changes stored calibration or configuration |
| `reset`, `selftest`, `test`, `touchcal`, `touchtest`, `sd_delete` | reboots, self tests needing cables, touch calibration, deletes files |
| `caloutput` with arguments, `output on`, `mode ... output` | switches an RF output on; the bench unit has an antenna on its port ([bench rules](../development/hardware_bench.md)) |
| `wait` | blocks the shell until a sweep condition; observed to leave the device unresponsive over USB |

## 3. Quirks

- **Deaf during a scan.** `scan <start> <stop> <points> <outmask>` sweeps and then prints the points; with a low RBW and a wide
  span it takes minutes (the previous driver allowed 10 min), and the device answers nothing until the scan ends. An
  abandoned scan keeps running; the next command is answered only after it ends. The firmware under the tinysa.org USB ID
  (bench, 2026-12-10) ends an abandoned scan when the port is reopened: the next open succeeds within about 1 s.
- **Stale input at open.** After a power-up the device prints a `tinySA Shell` banner, and bytes left from an earlier session
  come back as `?` replies (`(null)?`). Open sends an empty line and reads until `ch> ` followed by 50 ms of silence before
  the first command.
- **Generator mode.** Not offered: `mode ... output` is on the never-send list (the bench unit has an antenna). On a change
  to it the firmware starts the generator at its highest level.
- `lna` and `spur` print only their usage, not their state: the plugin sends a known value at open and reports the last value
  it sent.
- `sweep` without arguments printed `0 900000000 450` while `frequencies` listed 432.92–434.92 MHz on the bench unit. The
  plugin uses its own window for `scan` (§2b), so this does not affect frames. The display follows `sweep start/stop` and
  the window survives close and reopen: the session that wrote `sweep start 98000000` and `sweep stop 98100000` left the next
  recording's open `sweep` printing `98000000 98100000 450` (`ATinySaRunsInARunnerForSixtySeconds.jsonl`, the open just
  after the runner test's window write; an earlier session that had written 88–108 MHz showed `88000000 108000000 450`;
  recorded P3, bench unit).
- RBW filter shape is not documented; the plugin reports `spectrum.enbw_ratio` 1.065 (Gaussian) and says so in the
  parameter description.

## 4. Schema

MVP (step P3) implements the rows marked **P3**; the rest is listed so coverage is visible. Commands are shown as sent.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (low input); `generator` (low output) later | r in P3 | yes | `device.mode` | plugin copy / `mode low input` at open | P3 (read-only) |
| `sweep.start`, `sweep.stop` | real, Hz | model range (§2a) | rw | yes | `spectrum.start`/`stop` | plugin copy / `sweep start <f>`, `sweep stop <f>` | P3 |
| `sweep.center`, `sweep.span` | real, Hz | | rw | yes | `spectrum.center`/`span` | derived; a write sets start and stop | P3 |
| `sweep.points` | integer | 2 to the model's points (§2a) | rw | yes | `spectrum.points` | plugin copy, `scan` argument | P3 |
| `rbw`, `rbw.auto` | real, Hz; boolean | `allowed` from §2a | rw | yes | `spectrum.rbw` | `rbw` (prints e.g. `10kHz`) / `rbw <kHz>`, `rbw auto` | P3 |
| `attenuation`, `attenuation.auto` | real, dB; bool | 0–31, step 1 | rw | yes | `spectrum.attenuation` | `attenuate` / `attenuate <n>`, `attenuate auto` | P3 |
| `sweep_time` | real, s | 0.003–60 | rw | yes | `spectrum.sweep_time` | `sweeptime` / `sweeptime <s>` | P3 |
| `lna` | boolean | | rw | yes | `spectrum.preamp` | — / `lna on`, `lna off` | P3 |
| `spur_removal` | choice | off, on, auto | rw | yes | | — / `spur off`, `spur on`, `spur auto` | P3 |
| `trace[1].calc` | choice | off, minh, maxh, maxd, aver4, aver16, aver, quasi, log, lin | rw | yes | `spectrum.trace_mode` (off→clear_write, maxh→max_hold, minh→min_hold, aver4/aver16/aver→average, others `vendor:<name>`) | — / `calc 1 <m>`; effect on `scan` output unverified | later |
| `enbw_ratio` | real | 1.065 | r | no | `spectrum.enbw_ratio` | constant | P3 |
| `battery` | real, V | | r | no | | `vbat` (mV) | P3 |
| `status` | text | | r | no | | `status` | P3 |
| `continuous` | boolean | default true | rw | no | `spectrum.continuous` | plugin copy; false: `acquire` scans only when armed | P3 |
| action `single_sweep` | | | | | `spectrum.single_sweep` | arms one scan | P3 |
| stream `spectrum` | trace, channel `trace[1]` dBm vs Hz | | | | | `scan <start> <stop> <points> 2` | P3 |
| `ext_gain` | real, dB | −100–100 | rw | yes | | — / `ext_gain <dB>` | later |
| `avoid`, `ultra`, `direct`, `lna2`, `agc` | | see usage | rw | yes | | | later |
| `trigger`, `trigger.level` | choice; real dBm | auto, normal, single | rw | yes | | `trigger ...` | later |
| `marker[n].*` | | | rw | no | | `marker` | later |
| `generator.frequency`, `generator.level`, `generator.output`, `modulation.*` | | Ultra low output 0.1–900 MHz, −115 to −19 dBm | rw | | `generator.*` | `freq`, `level`, `output`, `modulation` | later (output never switched on at the bench) |
| `line` (display line), `text`, `remark`, `color` | | | w | no | | | later |

Coverage: P3 aims at the rows marked P3; every later row stays in this table until implemented.

## 5. Tests

- Unit tests replay recordings in `plugins/tinysa/tests/data/`.
- Hardware tests open `<address>?record=$RFBENCH_RECORD_DIR/<test>.jsonl` when `RFBENCH_RECORD_DIR` is set; the unit-test
  recordings in `tests/data/` are copies of these files, edited only by adding `quiet` lines. The fixture's teardown closes
  the device and runs `open_tinysa` once more (its open sends `output off`).
- Tests of a scan in progress insert `{"dir":"quiet"}` lines before the scan's output in a copy of a recording; each makes
  one 50 ms read time out. The pending-frame tests (`write`/`read` during a scan) let `Progress` return `pause` after the
  first; the busy-reporting test inserts them through the whole scan and pauses only once the frame has arrived, since
  pausing at the first would end the very scan whose busy extensions it checks.
- Hardware tests (`rfbench_hw_tinysa`, label `hardware`): with `RFBENCH_TINYSA_ANTENNA=1` an antenna on the RF port receives
  the FM band 88–108 MHz and `ATinySaSweepsTheFmBand` expects stations there. The generator output is never switched on.

### Hardware tests

Level 1 needs only the tinySA attached; a run whose tinySA is not found skips with a message naming it (plan P5h,
[bench rules](../development/hardware_bench.md)). Level 2 needs the signal path the variable names.

| Test | Level |
| --- | --- |
| `ATinySaIsDiscovered` | 1 |
| `ATinySaOpens` | 1 |
| `ATinySaReadsBackAttenuationAndRbw` | 1 |
| `ATinySaSweepsTheFmBand` | 2: `RFBENCH_TINYSA_ANTENNA=1` (an antenna on the RF port) |
| `ATinySaScanLongerThanTenSecondsReportsBusy` | 1 |
| `ATinySaScansOnceWhenArmed` | 1 |
| `ACloseDuringAThirtySecondScanReturnsWithin200MsAndTheNextOpenWaits` | 1 |
| `ATinySaRunsInARunnerForSixtySeconds` | 1, `hw_long` |
