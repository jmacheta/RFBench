# Plugin `file`: IQ recordings

## 1. Identity and connection

No hardware. The devices are the SigMF recordings in `recordings/` of the server's data directory
(`$XDG_DATA_HOME/rfbench/recordings/`; Windows: `%LOCALAPPDATA%\rfbench\recordings\`): the ones the server records
([protocol](../protocol.md#iq-recordings)) and files copied there. Address `file:<name>`, the file name without
`.sigmf-meta`, with `?`, `&`, `=` and `%` percent-encoded; an address takes no options. The device is labelled
`Recording <name>`.

## 2. File format

`<name>.sigmf-meta` and `<name>.sigmf-data`, 1 to 32 interleaved channels.

| Read | Use |
| --- | --- |
| `core:datatype` | `cf32_le`, `ci16_le` (full scale 32768), `ci8` or `cu8` (full scale 128, `cu8` around 128) |
| `core:num_channels`, `rfbench:channels[].label` | the channels and their names (`RX<n>` without one) |
| `core:sample_rate`, `captures[].rfbench:sample_rate` | the rate, per capture when the latter is there |
| `captures[].core:sample_start`, `core:frequency`, `core:datetime` | the segments, their centre and date; a capture without a frequency keeps the one before it, 0 at the start |
| `captures[].core:global_index`, `rfbench:gap` | a gap before the segment |
| `core:hw` | the recorded device |

Refused with the reason: a number of channels outside 1 to 32, data of several channels that does not hold whole samples
of each (unless `rfbench:complete` is false), another datatype, a non-conforming dataset (`core:dataset`,
`core:trailing_bytes`, `core:header_bytes`, `core:metadata_only`), captures out of order, no usable sample rate,
metadata over 16 MiB or nested too deeply, no samples. A data file that is shorter than its captures plays what it holds.
The files are untrusted input: the parser has a fuzz target (`sdk/device/fuzz/fuzz_sigmf.cpp`).

## 3. Quirks

- Blocks arrive at the recording's rate, about 50 a second (4096 samples to 1 Mi), cut at segment ends. A playback that
  falls more than 200 ms behind goes on from now.
- Stream time `x` counts the samples known to be lost, so a gap is a jump of `x` and sets `gap`.
- A change of centre or rate between segments is a new settings sequence with `device.values`.
- A computed spectrum needs a few tens of milliseconds of samples without a gap or a restart, so a shorter recording
  shows none.

## 4. Schema

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set |
| --- | --- | --- | --- | --- | --- | --- |
| `iq.center` | real, Hz | — | read | yes | `iq.center` | the current segment |
| `iq.sample_rate` | real, Hz | — | read | yes | `iq.sample_rate` | the current segment |
| `receiver` | choice | `rx1`...`rx<n>`, `both` (default); only with several channels | rw | yes | | the channel played, or all; a write changes the stream |
| `position` | real, s | 0 to the length | rw | no | | seeks; outside the range is `coerced`; reported every 250 ms |
| `loop` | boolean | default true | rw | no | | at the end without it, `continuous` turns off |
| `continuous` | boolean | default true | rw | no | `spectrum.continuous` | Run / Stop |
| `recording.length` | real, s | — | read | no | | |
| `recording.device`, `recording.date`, `recording.datatype` | text | — | read | no | | |
| action `single_sweep` | | | | | `spectrum.single_sweep` | plays the next 0.1 s |
| stream `rx` | iq, channels `rx[1]`...: those played, labelled; unit "" (full scale) | | | | | |

Not offered: playback speed.

## 5. Tests

`plugins/file/tests/`: `ut_file` on recordings the tests write, and the conformance suite (`rfbench_conformance_file`).
Recording and playback through the server are in `server/tests/ut_record.cpp` and `webui/e2e/recording.spec.ts`.
