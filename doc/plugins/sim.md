# Plugin `sim`: simulated devices

The simulated devices stand in for hardware in unit tests of the server and the web UI, and in CI. They behave like real
instruments in everything the server and the UI must handle: long sweeps, busy periods, mode changes, coerced values.

## Device `sim:analyzer`

| Id | Type, unit | Range / choices | Access | shapes_data | Tag |
| --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `generator` | rw | yes | |
| `sweep.start`, `sweep.stop` | real, Hz | 0–6 GHz | rw | yes | `spectrum.start`, `spectrum.stop` |
| `sweep.center`, `sweep.span` | real, Hz | | rw | yes | `spectrum.center`, `spectrum.span` |
| `sweep.points` | integer | 11–10001 | rw | yes | `spectrum.points` |
| `rbw`, `rbw.auto` | real, Hz (allowed 1-3-10 steps 10 Hz–3 MHz); boolean | | rw | yes | `spectrum.rbw` |
| `detector` | choice | `peak`, `sample`, `rms` (tag_value the same) | rw | yes | `spectrum.detector` |
| `trace_mode` | choice | `clear_write`, `max_hold`, `average` | rw | yes | `spectrum.trace_mode` |
| `sweep_time`, `sweep_time.auto` | real, s; boolean | 0.01–600 | rw | yes | `spectrum.sweep_time` |
| `tone.frequency`, `tone.level` | real, Hz; real, dBm | | rw | no | |
| `noise_floor` | real, dBm | | r | no | |
| `generator.frequency`, `generator.level`, `generator.output` | real Hz; real dBm; boolean | generator mode only | rw | no | `generator.*` |
| action `self_test` | long running, cancellable, 5 s, progress | | | | |
| action `single_sweep` | | | | | `spectrum.single_sweep` |
| stream `trace[1]` | trace, dBm vs Hz | analyzer mode only | | | |

Behavior:
- Auto sweep time = 2 × span / RBW² (span and RBW in Hz, result in s), clamped to the range; a wide span with a narrow RBW gives minutes. During a
  sweep the device is deaf: `acquire` calls `busy_until` with the sweep end and does not return early (like the tinySA).
- RBW requests are coerced to the nearest allowed value; `rbw.auto` sets RBW = span / 500 coerced.
- A trace is noise at `noise_floor` (detector-dependent spread) plus the tone; the provenance carries every `shapes_data`
  value; the settings sequence increments on every change of those.
- Changing `mode` changes the schema (§6.2 of the device model).
- The clock and the random source are injectable so that tests run without real waiting.
