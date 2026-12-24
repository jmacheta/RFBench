# Plugin `librecal`: LibreCAL electronic calibration module

## 1. Identity and connection

- USB `1209:4122` (also `0483:4122`), product string `LibreCAL`, serial number of 12 characters. A composite device: one
  CDC serial port, one vendor bulk interface and two mass-storage drives. The plugin uses the serial port.
- Address: `librecal:<serial>[?record=<file>]`, e.g. `librecal:5mOUNssjiikA`. Discovery finds the module in sysfs. It reports one this
  program has open as in use without touching it; every other one it opens and closes again, sending nothing, and reports
  as in use when another program holds the port.
- The serial port is opened exclusively; the baud rate is ignored.
- Firmware 0.2.1 or newer (the whole-file coefficient read). Bench unit: serial `5mOUNssjiikA`, firmware 0.3.0, 4 ports.
- One program at a time: the vendor interface takes the same commands and shares the firmware's line buffer, so
  LibreVNA-GUI connected to the module at the same time disturbs both.
- With `siglent/info.dat` on its user drive the module enumerates as `f4ec:1600` and is not found. Holding the Function
  button at power-up forces the normal mode.

## 2. Command protocol

One ASCII line per command, ended `\r\n`; one reply line ended `\r\n`. A set command answers an empty line, a failed or
unknown command `ERROR`. Keywords are case-insensitive, arguments are not. A reply is waited for 2 s.

| Command | Reply | Used for |
| --- | --- | --- |
| `*IDN?` | `LibreCAL,LibreCAL,<serial>,<firmware>` | open |
| `:PORTS?` | port count | open |
| `:COEFF:LIST?` | set names, comma separated, `FACTORY` first | open |
| `:PORT? <p>` | `NONE`, `OPEN`, `SHORT`, `LOAD`, `THROUGH <d>` | `port[p].standard` |
| `:PORT <p> NONE\|OPEN\|SHORT\|LOAD`, `:PORT <p> THROUGH <d>` | empty line | write of `port[p].standard` |
| `:TEMP?` | °C | `temperature` |
| `:TEMPerature:STABLE?` | `TRUE`, `FALSE` | `temperature.stable` |
| `:HEATer:POWer?` | W | `heater.power` |
| `:COEFF:NUM? <set> <name>` | point count, `0` for a missing set or file | before each table read |
| `:COEFF:GET? <set> <name>` | `START`, the Touchstone file, `END`; `START`, `ERROR` for a missing file | the coefficient tables |

`<name>` is `P<p>_OPEN`, `P<p>_SHORT`, `P<p>_LOAD` or `P<a><b>_THROUGH` with a < b.

Never sent:

| Command | Why |
| --- | --- |
| `:COEFFicient:CREATE`, `:ADD`, `:ADD_COMMENT`, `:FINish`, `:DELete` | write or delete coefficients |
| `:FACTory:ENABLEWRITE`, `:FACTory:DELete` | unlock or format the factory storage |
| `:TEMPerature <value>` | moves the heater target; the coefficients hold at the default one only |
| `:DATE_TIME <...>` | sets the clock |
| `:BOOTloader` | reboots into the bootloader |

## 3. Quirks

- Two commands sent at once get one reply: the second overwrites the first. One command is in flight at a time.
- After a reply that was not waited for (the call was closed or timed out), the next command first reads until 300 ms of
  silence, so a late reply is not taken as its own.
- The front buttons switch the standards at any time; the idle pass reads them back.
- A through sets both its ports; another standard on either end sets the other end to `NONE`.
- The temperature is stable 60 s after it last left the target by more than 0.25 °C, so never within a minute of power-up.
- A coefficient file of 1202 points takes 0.5 s (reflection) to 1.2 s (through); all 18 take 11 s. A read of every value
  therefore reports the tables read so far, without value for the others; a read naming a table's id fetches it.
- The sets are listed at open; a set created later shows after a reopen.
- The coefficient file is checked: option line `# GHz S RI R 50.0`, the value count of each line, finite values, rising
  frequency, and the point count `:NUM?` announced.
- The standards are far from ideal, so they are used with their coefficients only.

## 4. Schema

The device has no stream and no action; `acquire` reads the port states, the temperature, the stability and the heater
power and reports what changed. No parameter shapes data.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `port[1..4].standard` | choice | `none`, `open`, `short`, `load`, `through<m>` for each other port | read_write | no | `ecal.port_standard` | `:PORT?` / `:PORT` | implemented |
| `temperature` | real, °C | | read | no | | `:TEMP?` | implemented |
| `temperature.stable` | boolean | | read | no | `ecal.stable` | `:TEMPerature:STABLE?` | implemented |
| `heater.power` | real, W | | read | no | | `:HEATer:POWer?` | implemented |
| `coefficients.set` | choice | the sets of `:COEFF:LIST?` | read_write | no | `ecal.coefficient_set` | the plugin's own: the set the tables are read from | implemented |
| `coefficients.p<n>_open`, `_short`, `_load` | table: `frequency` (Hz), `s11_re`, `s11_im` | n 1..4 | read | no | `ecal.coefficients` | `:COEFF:GET?` | implemented |
| `coefficients.p<a><b>_through` | table: `frequency` (Hz), then `_re`, `_im` of `s11`, `s21`, `s12`, `s22`; S-port 1 is module port a | a < b | read | no | `ecal.coefficients` | `:COEFF:GET?` | implemented |
| `firmware`, `date_time` | | | | | | `:FIRMWARE?`, `:DATE_TIME?` | not implemented: the firmware version is in the device label; the clock only stamps files |
| coefficient writing | | | | | | | not implemented: never sent (section 2) |

A write that switches a port reads all ports back and reports the changed ones; an entry that a later entry undid is
`coerced`. A write of `coefficients.set` drops the tables read from the previous set.

## 5. Tests

- `tests/ut_librecal.cpp`: replay of sessions of the bench unit (`tests/data/`; the table session holds the first two and
  the last point of each file) and of sessions written in the test.
- `tests/conformance.cpp`: the suite on the replayed sessions; acquire and stop opt out, the device has no stream.
- `tests/hw_librecal.cpp` (label `hardware`): reads, every standard and through pair, all 18 tables, the idle pass. They
  send queries and `:PORT` only and end with all ports `none`; nothing is stored on the module. Skipped without a
  LibreCAL.
- `fuzz/fuzz_librecal_coefficients.cpp`: the coefficient file parser.
