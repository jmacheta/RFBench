# Plugin `tinysa`: tinySA Basic and Ultra

## 1. Identity and connection

- USB CDC serial, USB ID `0483:5740` **and** USB product string starting with `tinySA` (`tinySA` Basic, `tinySA4` Ultra).
  The ID alone is the generic STM32 virtual COM port and is shared with NanoVNA and development boards.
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
  abandoned scan keeps running; the next command is answered only after it ends.
- **Generator mode.** On a change to the generator mode the firmware mutes the output and starts the generator at its
  highest level; the plugin sets the lowest level before the mode change completes and keeps the output off.
- `lna` and `spur` print only their usage, not their state: the plugin sends a known value at open and reports the last value
  it sent.
- `sweep` without arguments printed `0 900000000 450` while `frequencies` listed 432.92–434.92 MHz on the bench unit: open
  question which one reflects the active sweep; P3 resolves it and records the answer here.
- RBW filter shape is not documented; the plugin reports `spectrum.enbw_ratio` 1.065 (Gaussian) and says so in the
  parameter description.

## 4. Schema

MVP (step P3) implements the rows marked **P3**; the rest is listed so coverage is visible. Commands are shown as sent.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer` (low input), `generator` (low output) | rw | yes | | — / `mode low input`, `mode low output` | P3 |
| `sweep.start`, `sweep.stop` | real, Hz | model range (Ultra 0–5.3 GHz? read from device) | rw | yes | `spectrum.start`/`stop` | from `frequencies` or `sweep` / `sweep start <f>`, `sweep stop <f>` | P3 |
| `sweep.center`, `sweep.span` | real, Hz | | rw | yes | `spectrum.center`/`span` | derived / `sweep center <f>`, `sweep span <f>` | P3 |
| `sweep.points` | integer | Ultra 2–450, Basic 2–290 | rw | yes | `spectrum.points` | `scan` argument | P3 |
| `rbw`, `rbw.auto` | real kHz → Hz; bool | 0.2–850 kHz device set | rw | yes | `spectrum.rbw` | `rbw` / `rbw <kHz>`, `rbw auto` | P3 |
| `attenuation`, `attenuation.auto` | real, dB; bool | 0–31, step 1 | rw | yes | `spectrum.attenuation` | `attenuate` / `attenuate <n>`, `attenuate auto` | P3 |
| `sweep_time` | real, s | 0.003–60 | rw | yes | `spectrum.sweep_time` | `sweeptime` / `sweeptime <s>` | P3 |
| `lna` | boolean | | rw | yes | `spectrum.preamp` | — / `lna on|off` | P3 |
| `spur_removal` | choice | off, on, auto | rw | yes | | — / `spur off|on|auto` | P3 |
| `trace[1].calc` | choice | off, minh, maxh, maxd, aver4, aver16, aver, quasi, log, lin | rw | yes | `spectrum.trace_mode` (off→clear_write, maxh→max_hold, minh→min_hold, aver*→average) | `calc` / `calc 1 <m>` | P3 |
| `battery` | real, V | | r | no | | `vbat` (mV) | P3 |
| `status` | text | | r | no | | `status` | P3 |
| `trace[1]` | stream: trace dBm vs Hz | | | | | `scan <start> <stop> <points> 2` | P3 |
| `ext_gain` | real, dB | −100–100 | rw | yes | | — / `ext_gain <dB>` | later |
| `avoid`, `ultra`, `direct`, `lna2`, `agc` | | see usage | rw | yes | | | later |
| `trigger`, `trigger.level` | choice; real dBm | auto, normal, single | rw | yes | | `trigger ...` | later |
| `marker[n].*` | | | rw | no | | `marker` | later |
| `generator.frequency`, `generator.level`, `generator.output`, `modulation.*` | | Ultra low output 0.1–900 MHz, −115 to −19 dBm | rw | | `generator.*` | `freq`, `level`, `output`, `modulation` | later (output never switched on at the bench) |
| `line` (display line), `text`, `remark`, `color` | | | w | no | | | later |

Coverage: P3 aims at the rows marked P3; every later row stays in this table until implemented.

## 5. Tests

- Unit tests replay recordings in `plugins/tinysa/tests/data/`.
- Hardware tests (`rfbench_hw_tinysa`, label `hardware`): the antenna on the RF port receives the FM band 88–108 MHz; a test
  may expect stations there. The generator output is never switched on.
