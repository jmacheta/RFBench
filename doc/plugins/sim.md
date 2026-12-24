# Plugin `sim`: simulated devices

The simulated devices stand in for hardware in unit tests of the server and the web UI, and in CI. They behave like real
instruments in everything the server and the UI must handle: long sweeps, busy periods, mode changes, coerced values.

## Discovery and address

`discover` always lists `sim:analyzer` (label `Simulated analyzer`, serial `sim-1`) and `sim:vna` (label `Simulated
network analyzer`, serial `sim-vna-1`), each `in_use` when its locator is in `DiscoveryContext::open`. `sim:ecal` (serial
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
| `clock_offset` | `sim:vna` only: seconds added to the frame times, as of a machine whose clock is off | 0 |
| `unstable` | `sim:ecal` only, 1: `temperature.stable` is false | 0 |
| `fail_write` | `sim:ecal` only: this write (from 1) answers `io_error` | 0 (never) |

An option that is not in the table, a `speed` that is not above 0, a `seed` or `disconnect_after` that is not a whole number and a `fail_open` or
`calibrated` other than 0 or 1 make `open` fail with `Error{Code::invalid_argument}`.

Unit tests construct the device with `std::unique_ptr<device::Device> make_sim_analyzer(device::Clock const &clock,
SimOptions const &options)` from `plugins/sim/src/include/rfbench/plugins/sim/sim_device.hpp`, where
`struct SimOptions { std::uint64_t seed = 1; double speed = 1; std::uint64_t disconnect_after = 0; bool fail_open =
false; bool calibrated = false; };` holds the options above; `make_sim_vna` with the same arguments creates `sim:vna`. `Driver::open` fills it from the address and calls it with the driver's member
`device::SteadyClock clock` (the driver outlives its devices).

## Device `sim:analyzer`

| Id | Type, unit | Range / choices | Access | shapes_data | Tag |
| --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `generator`, `iq`, `dpx` | rw | yes | `device.mode` |
| `sweep.start`, `sweep.stop` | real, Hz | 0–6 GHz | rw | yes | `spectrum.start`, `spectrum.stop` |
| `sweep.center`, `sweep.span` | real, Hz | 0–6 GHz | rw | yes | `spectrum.center`, `spectrum.span` |
| `sweep.points` | integer | 11–10001 | rw | yes | `spectrum.points` |
| `enbw_ratio` | real | 1.065 | r | no | `spectrum.enbw_ratio` |
| `rbw`, `rbw.auto` | real, Hz (allowed 1-3-10 steps 10 Hz–3 MHz); boolean | | rw | yes | `spectrum.rbw` |
| `detector` | choice | `peak`, `sample`, `rms` (labels Peak, Sample, RMS; tag_value the id) | rw | yes | `spectrum.detector` |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `average` (labels Clear/write, Max hold, Average; tag_value the id) | rw | yes | `spectrum.trace_mode` |
| `sweep_time`, `sweep_time.auto` | real, s; boolean | 0.01–600 | rw | yes | `spectrum.sweep_time` |
| `unit.power` | choice | `dBm`, `dBµV`, `dBmV`, `V`, `W` (id, label and `tag_value` the symbol) | rw | yes | `spectrum.level_unit` |
| `ref_level` | real, the level unit | | rw | no | `spectrum.ref_level` |
| `display.range` | real, dB | 10–200 | rw | no | `spectrum.display_range` |
| `tone.frequency`, `tone.level` | real, Hz; real, dBm | frequency 0–6 GHz | rw | no | |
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

Behavior:

- Defaults after open: analyzer mode, 88–108 MHz, 1001 points, RBW auto, detector `peak`, trace mode `clear_write`, sweep
  time auto, tone 100 MHz at −40 dBm, generator 100 MHz at −30 dBm with output off, reference level −20 dBm, display range
  100 dB. There is no device behind the simulation: open reads and sets nothing (device model §4 "open reads, close ends
  the session" holds vacuously), the device is born in its defaults, and close leaves nothing behind. The two display
  defaults are plugin-side values that put the default trace inside the axis −120…−20 dBm: the tone peaks at −40 dBm
  and the noise floor sits at −119 dBm (RBW 30 kHz from span / 500, coerced to the ladder).
  `display.range` outside 10–200 is `coerced` to the nearest limit (device model §4.2); `ref_level` takes any number.
- Auto sweep time = 2 × span / RBW² (span and RBW in Hz, result in s), clamped to 0.01–600 s; 1 GHz span at RBW 1 kHz gives
  600 s. `sweep_time` written by the user turns `sweep_time.auto` off.
- Parameters per mode: analyzer: `sweep.*`, `rbw`, `rbw.auto`, `detector`, `trace[1].mode`, `sweep_time`, `sweep_time.auto`,
  `unit.power`, `ref_level`, `display.range`, `max_input_level`, `trace[2].enabled`, `continuous`, `single_sweep`; iq: `iq.*`, `tone.modulation` and its settings; dpx: `sweep.center`, `sweep.span`, `noise_floor`, `enbw_ratio`; generator: `generator.*`; every mode: `mode`, `tone.frequency`, `tone.level`,
  `noise_floor`, `enbw_ratio`, `self_test`.
- `unit.power` follows the Units rule of device model §5: the `unit` of `ref_level` is the selected symbol, frames carry the
  selected unit (the trace is converted from the dBm it is generated in: 0 dBm is 223.6 mV at 50 Ω, so dBµV = dBm + 106.99,
  dBmV = dBm + 46.99, V and W linear),
  `provenance` carries it, the settings sequence rises, and a write of it sets `schema_changed`. As the FSH does (§3 of
  plugins/fsh.md), the reference-level number converts with the unit, so the display axis stays on the trace. The sim
  declares no range for `ref_level`, so only its value converts; the FSH converts its declared range with the same unit
  conversion (§4 of plugins/fsh.md).
- RBW requests are coerced to the nearest allowed value on a log scale (`coerced`); a written `rbw` turns `rbw.auto` off;
  `rbw.auto` sets RBW = span / 500 coerced. A number outside a range is `coerced` to the nearest limit and the result
  carries the value applied (device model §4.2). A write that would leave `sweep.start`
  above `sweep.stop` is `coerced`, not rejected (device model §4.2): the written edge wins and the other edge moves to it
  — the sim's smallest span is 0, so the window collapses onto the written edge; a window ending with start equal to stop
  is a zero-span window and applies. The window entries of a coerced write are `coerced` with the window the device holds.
  A negative `sweep.span` inverts the window without a written edge entry to keep: every window entry of the write is
  `rejected` and the window stands (device model §4.2).
- A sweep lasts `max(sweep_time / speed, 10 ms)` on the clock (timed waits, device model §8). `acquire` calls
  `busy_until(start + that duration)` only when the duration exceeds 2 s, like the tinySA. IQ blocks are not scaled by
  `speed`: they come at the real sample rate (4096 samples at 1 MS/s = 4.1 ms). On `pause` or
  `idle` it returns at once and the sweep stays pending; the next `acquire` waits for its end and delivers it. On `close`
  it returns at once. `read`, `run` and a write that changes no `shapes_data` value wait for the end of a pending sweep, like
  a deaf device, and keep its frame for the next `acquire`. A write that changes a `shapes_data` value drops the pending sweep at once and calls `not_busy` (the
  simulator can abort). It follows the busy rule of device model §4.5: `not_busy` when the output of a sweep that called `busy_until` is delivered,
  unless the next sweep calls `busy_until` at once.
- Trace value at frequency f, in dBm: noise floor + detector offset + Gaussian noise, power-summed with the tone.
  - noise floor = −174 + 10·log10(RBW · 1.065) + 10 dB (noise figure), also reported as `noise_floor`;
  - detector: `peak` +5 dB offset, σ 1 dB; `sample` −2.51 dB offset, σ 5.6 dB; `rms` 0 dB, σ 0.5 dB;
  - tone: Gaussian filter shape, level `tone.level` − 3.01·((f − tone.frequency) / (RBW / 2))² dB.
- Zero span (a window ending with start equal to stop, device model §6): the frame's `x` is `Grid{0, sweep_time, points}`
  in `s` — the level at the center against time — and the tone carries a fixed AM envelope (depth 0.5 at 100 Hz) so the
  envelope is visible in the frame; the spectrum view is unchanged (no sidebands are modelled). At span 0 the RBW auto
  gives the smallest ladder value and the sweep time auto its minimum (0.01 s).
- `trace[1].mode` `max_hold` and `average` (power, 10 sweeps) are done inside the simulator, so frames are already held.
- `tone.*` are not `shapes_data`: they change the simulated signal, not the measurement settings, so they do not increment
  the settings sequence. `generator.*` are the opposite: they carry the §5 tags, which fix the tagged generator parameters
  as `shapes_data` on every plugin (the generated signal is part of the measurement path, as on the RSA's tracking
  generator), so a write of one increments the settings sequence.
- **Overload and the input warning.** `max_input_level` is +20 dBm, a plugin-side constant: the simulated device
  has no data sheet, and the constant lets the server and e2e tests reach the input warning of
  [measurement.md#input-warning](../measurement.md#input-warning). A frame carries `overload` when the tone's level
  stands more than 10 dB above the reference level (converted to dBm in the selected unit) — the simulated ADC
  overranges, and the web UI's OVLD badge (webui.md) has something to show; the flag follows each frame and is not
  sticky.
- `device_sweep_count` counts sweeps since open; `enbw_ratio` 1.065 is a read-only parameter tagged `spectrum.enbw_ratio`.
- Changing `mode` or `trace[2].enabled` sets `schema_changed`. In generator mode `acquire` has no stream and returns at once.
- In dpx mode `acquire` delivers a `spectrum`, a `persistence` and a `spectrogram` frame every 100 ms: the noise floor with
  the tone, the bitmap's hits decaying by 0.9 a frame; a settings change clears both histories.
- In iq mode `acquire` delivers blocks of 4096 samples at the sample rate: the tone at `tone.frequency − iq.center` (when
  within ± rate / 2) plus noise at −60 dBFS; `x` continues across blocks (§6.3 of the device model). Every
  `iq.overflow_every`-th block skips one block of time and sets `gap`.
  `tone.modulation` modulates the tone: AM (scaled so that its peak stays at the tone's level), FM and PM by a sine, or
  QPSK with a symbol sequence that is the same in every run.
- `continuous` false: `acquire` delivers the armed sweep, otherwise returns at once.
- `self_test` takes 5 s / `speed`, reports progress every tenth of that, and returns `result` (type `text`) `pass` (declared in `Action::results`);
  `single_sweep` arms one sweep.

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
| `calibration.active` | text | `None`, or `SOLT` with `calibrated=1` | r | yes | `vna.calibration` |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` |
| stream `s_parameters` | trace, channels `s11`, `s21` (and `s12`, `s22` with `full`), complex linear, unit `""`, vs Hz | | | | |

Behavior:

- Defaults after open: 1.5–3.5 GHz, 501 points, IF bandwidth 1 kHz, stimulus −40 dBm, `forward`, continuous.
- A number outside its range is `coerced` to the nearest limit; a window edge written past the other edge moves that
  edge onto it; a negative span is `rejected`; `calibration.active` and unknown ids are `rejected`. A write that changes
  a `shapes_data` value raises the settings sequence and drops the running sweep; a change of `s_parameters.select` sets
  `schema_changed` (the stream's channels follow it).
- A sweep lasts `max(points / if_bandwidth / speed, 10 ms)` on the clock. The device answers reads and writes during a
  sweep, as the LibreVNA-GUI does, so it never reports busy. `continuous` false: only an armed sweep runs.
- The frame carries every `shapes_data` value as provenance and `uncalibrated` true while `calibration.active` is `None`.
- The device under test (`vna_model.cpp`) is a 5-pole Chebyshev band-pass filter, 0.1 dB ripple, centre 2.45 GHz,
  fractional bandwidth 12 %, resonator Q 300, between two 60 ps lines of 50 Ω. Its S-parameters come from one ABCD
  matrix, so it is passive and reciprocal (S12 = S21) and magnitude, phase, Smith chart, VSWR and group delay agree:
  in band S21 > −1.5 dB and S11 < −12 dB, at 1.5 and 3.5 GHz S21 < −60 dB and S11 > −0.5 dB.
- Noise: complex Gaussian, its level 110 dB below full reflection at −40 dBm and 1 kHz, falling 1 dB per dB of stimulus
  and rising with √(IF bandwidth / 1 kHz).

## Device `sim:ecal`

A four-port electronic calibration module for the server's calibration tests: `port[1..4].standard` (`none`, `open`,
`short`, `load`, `through<p>`), `temperature.stable`, `coefficients.set` (`FACTORY`) and the tables
`coefficients.p<n>_{open,short,load}` and `coefficients.p<a><b>_through`, 601 points from 0 to 6 GHz, with the `ecal.*`
tags of the LibreCAL. The standards are lossy delays, far from ideal. Its switches are one state per process, which a
`sim:vna` with the `ecal` option measures through a two-port error box: with every cabled port `none` that VNA sees its
filter, otherwise the standards. A sweep sees the switches as they were when it started.

## Commands per frame and per write

The simulated devices have no device stream to talk to: there are no commands to audit. A frame is a timed wait on the
clock (`busy_until` only past 2 s, see the behavior list above), a write is a copy plus the coercion rules, a read answers
from the device's state.

| | Per frame (`acquire`) | Per write |
| --- | --- | --- |
| Commands | none — a timed wait on the clock | none — a copy plus the coercion rules |

Test names: `ASimAnalyzerCoercesRbwToTheNearestAllowedValue`, `ASimSweepOfTenMinutesIsBusyUntilItsEnd`,
`ASimBusyEndsWhenTheSweepEnds`, `ASimModeChangeChangesTheSchema`, `ASimFrameCarriesProvenanceAndSequence`,
`ASimWriteAbortsAPendingSweep`, `ASimWriteRejectsNonFiniteValues`, `ASimArmedSweepDoesNotSurviveAModeChange`,
`ADriverDiscoversTheAnalyzerWithItsIdentityAndInUseFlag`, `ADriverOpenReadsTheAddressOptionsAndRejectsBadOnes`,
`ADriverFailOpenMakesOnlyTheFirstReadFail`, `ASimAcquireEndsItsBusyStateWhenAStopArrivesWithNoSweepPending`,
`ASimAutoSweepTimeFollowsSpanAndRbw`, `ASimWriteThatClampsTheWindowReportsTheReadBackValue`,
`ASimWriteOfAnUnchangedShapingValueWaitsOutOfTheSweep`, `ASimTraceHoldsTheToneAboveTheNoiseFloor`,
`ASimSelfTestCanBeCancelled`, `ASimSelfTestRunsToItsEndAndReportsPass`,
`ASimSecondTraceIsASecondChannelOfTheSameFrame`, `ASimIqBlocksAreContiguousInTime`, `ASimIqOverflowSetsGap`,
`ASimStoppedAnalyzerSweepsOnlyWhenArmed`, `ASimReadDuringASweepWaitsForItsEnd`,
`ASimSweepPendingAfterPauseIsDeliveredByTheNextAcquire`, `ASimDisconnectAfterEndsAcquireWithDisconnected`,
`TheSimModuleLoads`, `ASimCloseDuringASweepReturnsWithin200Ms`;
`ASimWindowWithStartAboveStopIsCoerced` (a `sweep.start` above `sweep.stop` and a `sweep.stop` below `sweep.start` are
`coerced` onto the written edge with span 0; a zero-span window applies),
`ASimRefLevelAndDisplayRangeArePluginSideValues` (defaults −20 dBm and 100 dB; writes apply and read back; a
`display.range` outside 10–200 is coerced to the limit); `ASimCoercesNumbersOutsideTheirRanges` (a `sweep_time`,
`sweep.points`, `sweep.start` and frequency outside the range is coerced to the nearest limit and carries the value
applied); `ASimUnitWriteChangesTheSchemaAndTheFrameUnit` (a write of `unit.power`
`dBµV` sets `schema_changed`, the schema's `ref_level` unit is `dBµV` and its value converts by +106.99, the frame's
channel unit is `dBµV` and `provenance` carries `unit.power`; `DBM` converts back);
`AWriteOfSweepTimeTurnsItsAutoSwitchOff` (a written `sweep_time` turns `sweep_time.auto` off);
`ASimNegativeSpanRejectsEveryWindowEntry` (a negative `sweep.span` rejects every window entry of the write, the window
stands); `ASimWriteOfRbwReportsTheNoiseFloorItMoves` (an `rbw` write reports the noise floor it moves in `changed`,
device model §4.2); `ASimZeroSpanFrameCarriesATimeAxis` (the zero-span frame's `x` is `Grid{0, sweep_time, points}` in
`s` and the provenance carries the sweep's settings), `ASimZeroSpanFrameShowsTheToneEnvelope` (the fixed AM envelope gives
the tone's level an 8–12 dB spread over the sweep); `SimVna.ASimVnaHasTheLibreVnaSchemaAndTags`,
`SimVna.ASimVnaFrameIsComplexLinearVsHzAndUncalibrated`, `SimVnaCalibrated.ASimVnaWithCalibrationDeliversCalibratedFrames`,
`SimVna.ASimVnaMeasuresABandPassFilterThatIsPassive` (the band limits above and |S11|² + |S21|² ≤ 1 at every point),
`SimVna.ASimVnaWindowWriteChangesTheNextFrame`, `SimVna.ASimVnaCoercesNumbersOutsideTheirRanges`,
`SimVna.ASimVnaFullSelectionAddsS12AndS22AndChangesTheSchema`, `SimVna.ASimVnaStoppedSweepsOnlyWhenArmed`;
`ASimToneMoreThanTenDbAboveTheReferenceLevelOverloadsTheFrame` (the tone at 0 dBm with the −20 dBm reference level puts
`overload` on the frames, the tone back at −40 dBm takes it off, and a reference level written up takes it off too),
`ASimMaxInputLevelIsAReadOnlyConstant` (it reads back +20 dBm and a write to it is `rejected`).
