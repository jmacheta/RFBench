# Plugin `sim`: simulated devices

Stand-ins for hardware in unit tests of the server and the web UI and in CI. They behave like instruments in what the server
and the UI must handle: long sweeps, busy periods, mode changes, coerced values. Tests construct them with `make_sim_analyzer`,
`make_sim_vna` and `make_sim_receiver` (`rfbench/plugins/sim/sim_device.hpp`) on an injected clock.

## Discovery and address

`discover` always lists `sim:analyzer` (label `Simulated analyzer`, serial `sim-1`), `sim:vna` (label `Simulated
network analyzer`, serial `sim-vna-1`) and `sim:receiver` (label `Simulated receiver`, serial `sim-receiver-1`), each `in_use` when its locator is in `DiscoveryContext::open`. `sim:ecal` (serial
`sim-ecal-1`) is listed only when it is open or among the configured addresses, and a configured `sim:vna?…` with
the `ecal` option is listed with that VNA's serial. Address options:

| Option | Meaning | Default |
| --- | --- | --- |
| `speed` | time runs this many times faster than the clock: a 60 s sweep takes 60 / speed s | 1 |
| `seed` | seed of the random source | 1 |
| `disconnect_after` | `sim:analyzer` and `sim:vna`: after this many sweeps or blocks `acquire` returns `Error{Code::disconnected}`; 0 never | 0 |
| `fail_open` | `sim:analyzer` only, 1: the first `read` returns `Error{Code::io_error}` | 0 |
| `calibrated` | `sim:vna` only, 1: `calibration.active` is `SOLT` instead of `None` | 0 |
| `ecal` | `sim:vna` only, two digits: the `sim:ecal` port each VNA port is cabled to through an error box, 0: none | the filter directly |
| `incomplete` | `sim:vna` only, 1: every frame says `complete` false | 0 |
| `cable` | `sim:analyzer` only, 1: the `iq` mode receives what a `sim:analyzer` in `generator` mode sends ([the cable](#the-cable)) | 0 |
| `rx_channels` | `sim:analyzer` only: 2 makes the IQ stream `rx` carry `rx[1]` and `rx[2]` (`RX1`, `RX2`), the second the first 6 dB weaker | 1 |
| `clock_offset` | `sim:vna` only: seconds added to the frame times, as of a machine whose clock is off | 0 |
| `unstable` | `sim:ecal` only, 1: `temperature.stable` is false | 0 |
| `line` | `sim:ecal` only, 1: the ports also take `zero<p>`, a through of no length, and `line<p>`, a line of 100 ps | 0 |
| `fail_write` | `sim:ecal` only: this write (from 1) answers `io_error` | 0 (never) |
| `reject_write` | `sim:analyzer` only: every entry of this write (from 1) is rejected | 0 (never) |

An option that is not in the table, a `speed` that is not above 0, an `rx_channels` that is not 1 or 2, a `seed` or `disconnect_after` that is not a whole number and a `fail_open` or
`calibrated` other than 0 or 1 make `open` fail with `Error{Code::invalid_argument}`.

## Device `sim:analyzer`

| Id | Type, unit | Range / choices | Access | shapes_data | Tag |
| --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `generator`, `iq`, `dpx` | rw | yes | `device.mode` |
| `sweep.start`, `sweep.stop` | real, Hz | 0–6 GHz | rw | yes | `spectrum.start`, `spectrum.stop` |
| `sweep.center`, `sweep.span` | real, Hz | 0–6 GHz | rw | yes | `spectrum.center`, `spectrum.span` |
| `sweep.points` | integer | 11–10001 | rw | yes | `spectrum.points` |
| `enbw_ratio` | real | 1.065, `analyzer` mode only | r | yes | `spectrum.enbw_ratio` |
| `rbw`, `rbw.auto` | real, Hz (allowed 1-3-10 steps 10 Hz–3 MHz); boolean | | rw | yes | `spectrum.rbw` |
| `vbw`, `vbw.auto` | real, Hz (steps as `rbw`); boolean | auto: the RBW | rw | yes | `spectrum.vbw` |
| `detector` | choice | `peak`, `sample`, `rms` (labels Peak, Sample, RMS; tag_value the id) | rw | yes | `spectrum.detector` |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `average` (labels Clear/write, Max hold, Average; tag_value the id) | rw | yes | `spectrum.trace_mode` |
| `sweep_time`, `sweep_time.auto` | real, s; boolean | 0.01–600 | rw | yes | `spectrum.sweep_time` |
| `unit.power` | choice | `dBm`, `dBµV`, `dBmV`, `V`, `W` (id, label and `tag_value` the symbol) | rw | yes | `spectrum.level_unit` |
| `ref_level` | real, the level unit | | rw | no | `spectrum.ref_level` |
| `display.range` | real, dB | 10–200 | rw | no | `spectrum.display_range` |
| `tone.frequency`, `tone.level` | real, Hz; real, dBm | frequency 0–6 GHz | rw | no | |
| `tone.harmonics` | real, dBc of the 2nd, each further one 10 dB lower, to the 5th | −200 (off) – 0 | rw | no | |
| `spur.frequency`, `spur.level` | real, Hz; real, dBm | level −200 (off) – 0 | rw | no | |
| `tone.pulse.duty`, `tone.pulse.period` | real, % and s | 1–100 %, 100 is unmodulated; 1 µs–10 s | rw | no | |
| `noise_floor` | real, dBm | | r | no | |
| `max_input_level` | real, dBm | | r | no | `device.max_input_level` |
| `generator.frequency`, `generator.level`, `generator.output` | real Hz; real dBm; boolean | frequency 0–6 GHz; generator mode only | rw | yes | `generator.*` |
| action `self_test` | long running, cancellable, 5 s, progress | | | | |
| action `single_sweep` | | | | | `spectrum.single_sweep` |
| `continuous` | boolean | default true | rw | no | `spectrum.continuous` |
| `trace[2].enabled` | boolean | default false; adds channel `trace[2]` (detector `sample`) | rw | yes | `spectrum.trace_enabled` (device model §5 Device traces) |
| stream `spectrum` | trace, channels `trace[1]` and, when enabled, `trace[2]`; in the level unit vs Hz | analyzer mode only | | | |
| `iq.center` | real, Hz | 0–6 GHz | rw | yes | `iq.center` |
| `iq.sample_rate` | real, Hz | allowed 1e6, 2e6, 4e6 | rw | yes | `iq.sample_rate` |
| `iq.overflow_every` | integer | 0–1000 blocks, 0 = never | rw | no | |
| `tone.modulation` | choice | `none`, `am`, `fm`, `pm`, `psk`; default `none`; iq mode | rw | no | |
| `tone.am.depth`, `tone.am.rate` | real % and Hz | 0–100 %, default 50; 1 Hz–1 MHz, default 1 kHz; with `am` | rw | no | |
| `tone.fm.deviation`, `tone.fm.rate` | real, Hz | 0–2 MHz, default 5 kHz; 1 Hz–1 MHz, default 1 kHz; with `fm` | rw | no | |
| `tone.pm.deviation`, `tone.pm.rate` | real rad and Hz | 0–100 rad, default 1; 1 Hz–1 MHz, default 1 kHz; with `pm` | rw | no | |
| `tone.psk.symbol_rate` | real, Hz | 1 Hz–2 MHz, default 10 kHz; with `psk` | rw | no | |
| stream `rx` | iq, channel `rx[1]`, 4096 samples per block | iq mode only | | | |
| `sweep.center`, `sweep.span` in dpx mode | real, Hz | the DPX window | rw | yes | `spectrum.center`, `.span` |
| streams `spectrum`, `persistence`, `spectrogram` in dpx mode | trace; `trace[1]` in dBm; two-dimensional `persistence` (101 columns x 51 rows, 0 to -100 dBm) and `spectrogram` (101 columns, up to 20 lines, y in s) | dpx mode only | | | |

Behaviour (the general rules of [device model §4.2](../device_model.md#42-read-and-write) apply: out-of-range values are
coerced, a negative span is rejected, a start above the stop moves the other edge onto the written one):

- Defaults: analyzer mode, 88-108 MHz, 1001 points, RBW auto, `peak`, `clear_write`, sweep time auto, tone 100 MHz at -40 dBm,
  generator 100 MHz at -30 dBm off, reference level -20 dBm, display range 100 dB.
- RBW coerces to the nearest allowed value on a log scale; `rbw.auto` is span / 500 coerced. Auto sweep time is
  2 x span / RBW^2, clamped to 0.01-600 s.
- A sweep lasts `max(sweep_time / speed, 10 ms)` and calls `busy_until` when over 2 s. IQ blocks come at the real sample rate.
  A write of a `shapes_data` value drops the pending sweep; other writes, `read` and `run` wait for it and keep its frame.
- Trace value: noise floor (-174 + 10 log10(RBW x 1.065) + 10 dB, also `noise_floor`) plus detector offset and Gaussian noise
  (`peak` +5 dB, sigma 1; `sample` exponential power, whose level is -2.51 dB, sigma 5.6; `rms` 0, sigma 0.5), power-summed with a Gaussian-filtered tone,
  its harmonics and the spur. A VBW below the RBW narrows the noise's scatter by the square root of their ratio.
- A pulsed tone and its harmonics: `peak` reads the full level, `rms` 10 log10(duty) less, `sample` hits a pulse or not.
- Zero span: `x` is `0..sweep_time` in s, the tone carries an AM envelope (depth 0.5 at 100 Hz); a pulsed one is on or off.
- `max_hold` and `average` (power, 10 sweeps) are held inside the simulator.
- `unit.power` converts frames and `ref_level` and changes the schema.
- `tone.*` change the signal and are not `shapes_data`; `generator.*` are. `max_input_level` is +20 dBm; a frame carries
  `overload` when the tone is more than 10 dB above the reference level
  ([input warning](../measurement.md#input-warning)).
- IQ mode: 4096-sample blocks, the tone at `tone.frequency - iq.center` plus -60 dBFS noise; `tone.modulation` adds AM, FM, PM
  or QPSK; every `iq.overflow_every`-th block skips one and sets `gap`.
- DPX mode: a `spectrum`, `persistence` and `spectrogram` frame every 100 ms.
- `self_test` takes 5 s / `speed`, reports progress and returns `result` `pass`.

## Device `sim:vna`

The network analyzer mode of the LibreVNA (librevna.md §4), for the S-parameter views of the web UI: the stream and the ids
below with the LibreVNA's tags, a subset of its parameters. Its device label is `Simulated network analyzer`; it has no mode parameter.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag |
| --- | --- | --- | --- | --- | --- |
| `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` | real, Hz | 0–6 GHz | rw | yes | `spectrum.start` … `spectrum.span` |
| `sweep.points` | integer | 2–4501 | rw | yes | `spectrum.points` |
| `if_bandwidth` | real, Hz, log scale | 10 Hz–50 kHz | rw | yes | `vna.if_bandwidth` |
| `generator.level` | real, dBm | −40–0, the stimulus level | rw | yes | `generator.level` |
| `s_parameters.select` | choice | `forward` (`tag_value` `s11,s21`), `full` (`s11,s21,s12,s22`) | rw | yes | `vna.parameters` |
| `sweep.type` | choice | `frequency`, `power`, `segments` | rw | yes | |
| `sweep.stimulus_frequency` | real, Hz | 0–6 GHz, the power sweep's | rw | yes | |
| `sweep.power_start`, `sweep.power_stop` | real, dBm | −40–0, the power sweep's | rw | yes | |
| `sweep.segments` | table | [segments](../device_model.md#segmented-sweep) | rw | yes | `vna.segments` |
| `calibration.active` | text | `None`, or `SOLT` with `calibrated=1` | r | yes | `vna.calibration` |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` |
| stream `s_parameters` | trace, channels `s11`, `s21` (and `s12`, `s22` with `full`), complex linear, unit `""`, vs Hz | | | | |

Behaviour (coercion as above):

- Defaults: 1.5-3.5 GHz, 501 points, IF bandwidth 1 kHz, -40 dBm, `forward`, continuous; power sweep -30 to -10 dBm at 2.45 GHz.
- A sweep lasts `max(points / if_bandwidth / speed, 10 ms)`; the device answers reads and writes meanwhile and never reports
  busy. A change of `s_parameters.select` changes the stream's channels.
- A power sweep runs over `sweep.power_start`…`stop` (x in dBm) at `sweep.stimulus_frequency`; S21 is the filter's behind
  an amplifier that loses 0.2 dB per dB above -20 dBm, so its 1 dB compression point is at -15 dBm.
- Frames carry every `shapes_data` value and `uncalibrated` while `calibration.active` is `None`.
- The device under test (`vna_model.cpp`) is a passive, reciprocal 5-pole Chebyshev band-pass at 2.45 GHz (fractional bandwidth
  12 %) between two 60 ps lines, so magnitude, phase, Smith chart, VSWR and group delay agree.
- Noise: complex Gaussian 110 dB below full reflection at -40 dBm and 1 kHz, following stimulus and IF bandwidth.

## Device `sim:receiver`

A measuring receiver: it reads levels at one frequency, scans ranges and measures the peaks it found again. It has no
mode parameter.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag |
| --- | --- | --- | --- | --- | --- |
| `receiver.frequency` | real, Hz | 9 kHz–7 GHz | rw | no | `receiver.frequency` |
| `receiver.rbw` | real, Hz | 200 Hz, 1, 9, 10, 100, 120 kHz, 1 MHz | rw | no | |
| `receiver.time` | real, s | 10 µs–100 s | rw | no | |
| `receiver.attenuation`, `receiver.preamp` | choice | `auto`, `0`, `10`, `20`, `30`; `off`, `on` | rw | no | |
| `level[1..3].detector` | choice | the detectors below; `off` from `level[2]` on | rw | no | `receiver.detector` |
| `scan.ranges` | table | [scan ranges](../device_model.md#scan-ranges), up to 10 | rw | yes | `receiver.scan` |
| `detector`, `trace[2].detector` | choice | `peak`, `quasi_peak`, `cispr_average`, `cispr_rms`, `average`, `rms` | rw | yes | `spectrum.detector` |
| `trace[2].enabled` | boolean | default true | rw | yes | `spectrum.trace_enabled` |
| `unit.power` | choice | `dBµV`, `dBm` | rw | yes | `spectrum.level_unit` |
| `ref_level`, `display.range` | real, level unit; dB | | rw | no | `spectrum.ref_level`, `spectrum.display_range` |
| `continuous`; action `single_sweep` | boolean, default false | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` |
| `peaks.count` | integer | 1–50 per trace | rw | no | |
| `scan.peaks` | table | up to 100 rows; a written level is replaced by that of the last scan | rw | no | `receiver.peaks` |
| `final[1..2].detector`, `final.time` | choice; real, s | the detectors; 10 µs–100 s | rw | no | |
| `scan.final` | table | | r | no | `receiver.peaks` |
| action `peak_search` | fills `scan.peaks` from the last whole scan | | | | |
| action `final_measurement` | long running, cancellable, `final.time` at each peak | | | | |
| stream `scan` | trace, `trace[1]` and `trace[2]` vs Hz | | | | |
| stream `level` | reading, `level[1..3]` | | | | |

Behaviour (coercion as above):

- Defaults: 150 kHz–30 MHz in 4 kHz steps with 9 kHz and 1 ms, 30 MHz–1 GHz in 40 kHz steps with 120 kHz and 0.1 ms;
  about 10 s in all.
- A scan lasts the sum of its times / `speed` and grows on screen every 100 ms; the device answers meanwhile. Readings
  come every `receiver.time`, at least 100 ms apart, while no scan runs.
- The input holds the pulses of a switching supply at multiples of 130 kHz, falling 25 dB per decade, and the harmonics of
  a 25 MHz clock. Of the pulses the quasi-peak detector reads 6 dB less than the peak, CISPR RMS 15 and CISPR average 20;
  of the clock all read the same. The levels are made up, not weighted from pulses.
- What an action puts in a table reaches the clients at the next `acquire`.

## The cable

With `cable=1` the `iq` mode has `antenna` (`a`, `b`), `gain` (0–40 dB), `gain.lna` (steps of 10) and `gain.pga` (steps
of 5), and hears, instead of its own tone, the generator of the process through 20 dB of loss. It reads
`dBm_at_input + 10 - 10·log10(f / 100 MHz) + 1.2·lna + pga - 22` dBFS, 6 dB less on antenna `b`; above full scale the
block says `overload`. The generator gives no more than -12 dBm, and at 5 MHz a fixed -30 dBm arrives whatever its level.

## Device `sim:ecal`

A four-port electronic calibration module for the server's calibration tests: `port[1..4].standard` (`none`, `open`,
`short`, `load`, `through<p>`), `temperature.stable`, `coefficients.set` (`FACTORY`) and the tables
`coefficients.p<n>_{open,short,load}` and `coefficients.p<a><b>_through`, 601 points from 0 to 6 GHz, with the `ecal.*`
tags of the LibreCAL. The standards are lossy delays, far from ideal. Its switches are one state per process, which a
`sim:vna` with the `ecal` option measures through a two-port error box: with every cabled port `none` that VNA sees its
filter, otherwise the standards. A sweep sees the switches as they were when it started.
