# Plugin `nanovna`: NanoVNA-H, NanoVNA-H4, NanoVNA V2, LiteVNA

Written from the firmware's source and the manuals. **Not tried on a device yet.**

## 1. Identity and connection

- Two dialects, told apart by the USB ID of the serial port:

  | USB ID, product | Devices | Dialect |
  | --- | --- | --- |
  | `0483:5740`, `NanoVNA…` | NanoVNA-H, NanoVNA-H4 | text shell (§2) |
  | `04b4:0008` | NanoVNA V2, V2 Plus, V2 Plus4, LiteVNA | registers (§3) |

  The tinySA has the ID `0483:5740` too; its product is `tinySA…`. The first NanoVNA firmware names itself `ChibiOS/RT Virtual COM Port`,
  as any board with that system does, and is not listed.
- Address: `nanovna:<port>[?max_frequency=<Hz>][&record=<file>]`, e.g. `nanovna:/dev/ttyACM0`, `nanovna:COM5`. The serial number is the same
  on every unit, so the address holds the port.
- Upper frequency: 2 GHz for the text shell. For the registers 3 GHz, 4.4 GHz from hardware revision 4 (V2 Plus4), 6.3 GHz when the USB product
  contains `Lite`. No register tells a LiteVNA from a V2: `max_frequency` corrects a wrong guess.

## 2. The text shell

A command ends with `\r`, has at most 63 characters and four arguments. The reply is the echo, the lines (`\r\n`) and the prompt `ch> `.
A reply is waited for 2 s, a scan for that and twice its expected time.

| Command | Reply | Used for |
| --- | --- | --- |
| `version` | the version | open |
| `sweep` | `<start> <stop> <points>` | the window at the open |
| `scan <start> <stop> <points> 6` | a line per point: S11 re, im, S21 re, im | the sweep |
| `bandwidth` | `bandwidth <n> (<Hz>Hz)` | `if_bandwidth` |
| `bandwidth <Hz> 1` | the same; the second argument makes the first one hertz | |
| `power`, `power 0`…`3`, `power 255` | `power: <n>` below a usage line | `generator.drive`: 2, 4, 6, 8 mA, auto |
| `cal`, `cal on`, `cal off` | the calibration's parts, with `cal'ed` while it is applied | `calibration.apply` |
| `edelay`, `edelay <ps>` | ps | `s11.delay` |
| `s21offset`, `s21offset <dB>` | dB | `s21.offset` |
| `vbat` | `<n> mV` | `battery.voltage` |
| `recall <slot>` | nothing; `Err, default load` for an empty slot | `calibration.slot` |
| `resume` | nothing | the close |

A command the firmware does not know is answered `<command>?`; its parameter is then absent.

Never sent:

| Command | Why |
| --- | --- |
| `save`, `saveconfig`, `clearconfig`, `config` | write or erase stored settings and calibrations |
| `cal reset`, `cal done`, `cal load`… | overwrite the calibration in use |
| `touchcal`, `tcxo`, `vbat_offset`, `threshold`, `usart_cfg` | change the device's own adjustment |
| `sd_delete` | deletes files |
| `reset` | restarts the device, also into its update mode |

- The firmware does not end a scan early. The plugin makes a sweep of scans of about 0.2 s, so a stop is quick, the trace fills as it goes,
  and the number of points is not the device's 101 or 401.
- A scan stops the sweep on the device's screen. The close puts the device's `sweep` back and sends `resume`.
- The highest IF bandwidth depends on the build; it is worked out of the one held at the open.
- The delay of S21 is left out: some firmware sets the delay of S11 when asked for it.

## 3. The registers

An opcode, a register address and little-endian data. Only reads are answered, without an end mark, so every read is followed by the opcode
`0d`, answered `2`.

| Bytes | Meaning |
| --- | --- |
| `00` | nothing; eight of them end a half-sent command |
| `10 <r>` | read a byte |
| `20 <r>`, `21 <r>`, `23 <r>` | write 1, 2, 8 bytes |
| `18 30 <n>` | read n records of the sweep |

| Register | Meaning |
| --- | --- |
| `00`, `10` | start and step of the sweep, Hz, 8 bytes |
| `20`, `22` | points, measurements per frequency, 2 bytes |
| `26` | writing 2 gives the screen back to the device; sent at the close after a sweep |
| `30` | the records; any write empties them |
| `42` | level above 140 MHz: 3 the highest, 2, 1, 0 each 3 dB lower |
| `f2`, `f3`, `f4` | hardware revision, firmware version; major `ff` is the update mode, which is refused |

A record has 32 bytes: the reference, the reflected and the through wave as pairs of int32, then the index of the frequency (uint16).
S11 and S21 are the ratios to the reference.

- The first write of a sweep switches the screen to "USB mode". The device then sweeps without end; its records are taken in order. A hole starts
  the sweep again at the next record 0, and four sweeps without a whole one are an error.
- The step is whole hertz, so the last frequency may differ from the stop by half a hertz per point; the axis shows the true one.
- The device's own window and calibration cannot be read, and its data is uncorrected: calibrate in RFBench.
- Register `40` has different meanings in the manuals of the V2 and the LiteVNA and is not used. No other register is written.

## 4. Schema

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Dialect |
| --- | --- | --- | --- | --- | --- | --- |
| `sweep.start`, `.stop`, `.center`, `.span` | real, Hz | §1, from 1.6 kHz (shell) or 50 kHz (registers); whole hertz | rw | yes | `spectrum.*` | both |
| `sweep.points` | integer | 2…10001 (shell), 2…1024 (registers) | rw | yes | `spectrum.points` | both |
| `if_bandwidth` | real, Hz | the highest ÷ 1…512 | rw | yes | `vna.if_bandwidth` | shell |
| `generator.drive` | choice | auto, 2, 4, 6, 8 mA (shell); maximum, −3, −6, −9 dB (registers), no value until set | rw | yes | | both |
| `calibration.apply` | boolean | | rw | yes | | shell |
| `s11.delay` | real, s | | rw | yes | | shell |
| `s21.offset` | real, dB | | rw | yes | | shell |
| `calibration.slot` | choice | slot 0…6; writing one loads its window and calibration; no value until then and after an empty slot | rw | yes | | shell |
| `average.count` | integer | 1…255 measurements per frequency | rw | yes | | registers |
| `battery.voltage` | real, V | | r | no | | shell |
| `calibration.active` | text | `Device`, `None` | r | yes | `vna.calibration` | both |
| `continuous` | boolean | | rw | no | `spectrum.continuous` | both |
| `single_sweep` | action | | | | `spectrum.single_sweep` | both |
| `s_parameters` | stream | `s11`, `s21` over Hz | | | | both |

Both ports are fixed: port 1 transmits, so there is no S12 and S22. Left out: the device's display settings (traces, markers, transform,
smoothing), its screenshot, and its SD card.

## 5. Tests

`ut_nanovna.cpp` and `conformance.cpp` run on `fake_nanovna.hpp`, which answers as the firmware's source says. There is no recording and no
hardware test yet.
