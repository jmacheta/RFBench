# Measurement (layer 2)

Layer 2 computes from frames: traces, markers, measurements, limits, [VNA formats](#vna-formats), IQ spectrum and
views, and the math of the [VNA calibration](#calibration). The library `measure/` (`rfbench_measure`, namespace
`rfbench::measure`) computes, the server keeps the state and speaks [the protocol](protocol.md#layer-2), the
[web UI](webui.md#layer-2) shows the results. Nothing in it is device-specific: it reads the frame, the schema's tags and
the provenance ([architecture](architecture.md#layer-2-measurement)). The protocol document lists the request and result
fields; this one says what they compute.

## Rules that are fixed

- Inputs are frames with provenance ([device model](device_model.md) §6). A function that needs a parameter value takes
  it from the frame's provenance through its tag, never from the current device values. The
  [input warning](#input-warning) is the exception: it reads the device's current `max_input_level`.
- Only complete frames whose settings sequence is at least the one of the last write are used. A
  [running sweep](device_model.md#6-frames) is processed on a copy of the state, so traces and markers follow it and only
  the whole sweep counts in a hold or an average.
- Trace averaging is done in linear power, in the frame's unit.
- Max/min hold detects missed sweeps from `device_sweep_count` when the device has one, otherwise from a jump in
  `sequence`; a gap marks the held trace incomplete ("k of n sweeps"). Holding or averaging on top of a device hold or
  average happens only when the user asks, and is labeled.
- Noise density: N = P − 10·log10(RBW · ENBW ratio) + C, with C from the provenance:
  - detector `sample` and no averaging: C = 2.51 dB (the mean of the logarithm of an exponentially distributed power
    lies 2.51 dB below the logarithm of its mean);
  - detector `rms`, or layer-2 averaging: C = 0;
  - a device average: no result (its averaging domain is unknown);
  - detector `peak`, `neg_peak`, `normal`, `auto_peak`, `average_voltage` or `vendor:*`, or a held trace: no result.

  Layer-2 power averaging keeps the C of its input, except over single samples (detector `sample` without device
  averaging) and the mean over the points of a band, where C = 0. Without an ENBW ratio the result uses 1 and warns; without an RBW there is no result.
- A measurement is a function from frames and parameters to a result and warnings. It never changes device settings.
- A value that cannot be computed is reported with a reason, never guessed.

## State: per client and stream

Each client keeps its own settings and state per (device, trace stream): the traces, excursion, markers, running
averages and holds, memories, measurement, limit lines, ripple tables, group delay aperture, transducer chain, port extension and fixtures. Two tabs on one device never change what the other sees. The state is dropped when
the client unwatches or disconnects; the client sends its settings again after a new watch.

## Traces

A (client, stream) has **traces 1–12**. A trace has:

- a **source**: a channel id of the stream (`trace[1]`, `s21`, …); `""` is the stream's first channel. By default trace
  n is the n-th channel in `clear_write` and the others are `blank`;
- a **mode**: `clear_write`, `average`, `max_hold`, `min_hold`, `view` (frozen at its last result) or `blank` (not
  computed);
- an **average count** 2–10000, used by `average`;
- a [**smoothing**](#smoothing) aperture, on a complex source;
- a [**math** and an **offset**](#trace-math);
- up to four [**memories**](#memories).

Several traces can take one source: a clear/write and an average of S21 come from the same sweep and need no second
device trace. Detectors are the device's (`detector`, `trace[n].detector`), and layer 2 never writes them. The trigger
belongs to the acquisition, not to a trace.

- A `view` trace shows its last result; one that never computed (view from the start, from `blank`, or after
  `measure.reset`) freezes the first frame it sees.
- `measure.reset` restarts every trace; a change of a trace's mode, source or count restarts that trace.
- When the source channel leaves the stream (device trace switched off, S-parameter no longer measured) the trace delivers nothing and
  its state is cleared; `measure.set` refuses a source that is no channel.

**The processed frame.** A client whose layer 2 is active gets one channel per non-blank trace, in trace-number order,
each with its source channel's id (a source appears twice when two traces share it), then the channels no non-blank
trace sources, raw and in schema order. The `measure` header has one entry per non-blank trace.

## Transducers

A stream carries up to 8 factors `{name, enabled, kind, points}`: `name` unique, `points` 2–1024 `[Hz, dB]` pairs,
ascending above 0.

| Kind | For | The level |
| --- | --- | --- |
| `loss` | cable, LISN, attenuator | plus the factor |
| `gain` | preamplifier | minus the factor |
| `antenna` | antenna factor in dB(1/m); at most one enabled | converted to dBµV (50 Ω) plus the factor, unit `dBµV/m` |

The chain corrects the device's frame **before anything else reads it**, on real channels of a 1-D frame, at each point
of a Hz axis (zero span: at `spectrum.center`). An unprocessed frame is corrected too. S-parameter streams take none.

- Interpolation is linear in dB over log f; enabled factors add, each on its own grid.
- A point outside any enabled table is NaN (a gap), as is every point of a zero span without center frequency or of a
  unit the chain cannot correct (antenna factor: dBm, dBµV, dBmV, dBV, V, W; otherwise any dB unit, V, W). Markers and
  peak searches skip NaN points; a measurement whose window holds one is refused (harmonics, TOI and the peak table skip
  them with a warning); limit lines and ripple tables give no verdict unless they fail elsewhere.
- With `dBµV/m`, channel power, ACLR, CNR, TOI and the gated measurement are refused (no 50 Ω power).
- The reference level stays the device's: a line relative to it is not evaluated while the chain applies, and the plots
  fit their level axis to the data.
- **Level offset** (`level_offset`, -200–200 dB, positive raises: 20 for a 20 dB attenuator in front) is added with the
  chain to every dB, `W` or `V` channel, also alone, on any x axis and without a center frequency. Changing it restarts
  averages and holds; a line relative to the reference level counts the reference level plus the offset. S-parameter
  streams take none. The corrected provenance carries `level_offset`.
- Changing enabled kinds or points restarts averages and holds; `view` traces and memories keep their values.

The corrected provenance carries `transducers` as `name (kind), …`; a device's own `correction.transducer` stays on
beside it.

## Port extension and fixtures

An S-parameter stream carries a port extension and up to 8 fixtures that move the reference plane of `s11`, `s21`,
`s12`, `s22` **before anything else reads them**. Port extension applies first, then the fixtures; each has its own
switch, and the [calibration](#calibration) is unaffected.

**Port extension.** Per port a one-way delay τ and a one-way loss L(f) = DC loss + loss·√(f/f₀) dB (`loss` given at
f₀). Port p contributes a_p = 10^(L_p/20)·e^(j2πfτ_p); S_ij is multiplied by a_i·a_j.

**Auto extension** (from the last frame, with an open or a short at the end of the line): the delay is the slope of the
unwrapped reflection phase (least squares, the phase at 0 Hz free), the losses the least-squares fit of −½·return loss
against √(f/f_max). The delay is unambiguous only up to **1/(4·Δf)**; a longer line gives a wrong value that nothing
shows. Refused with fewer than 3 points, without a frequency span, or when any point's reflection is below −10 dB. It
changes no setting.

**Fixtures.** Per port an ordered list of two-port networks, each `deembed` or `embed`, with `vna_side` (the file port
facing the VNA). Entries apply in list order at the VNA side of the data: de-embedding peels from the VNA inward, so the
first entry is the one nearest the VNA.

- With all four S-parameters, the computation is on wave cascade (T) matrices; a singular point (S21 = 0) is NaN.
- With only `s11` or `s22`, the DUT is a one-port at that port; the other port's fixtures do not apply. Any other set
  (`s11` and `s21`) applies no fixtures and warns.
- File points are interpolated linearly in re/im, never extrapolated. Zero span uses the provenance's center.
- **Files:** Touchstone 1.1 `.s2p`: option line `# <Hz|kHz|MHz|GHz> S <MA|DB|RI> R 50` (defaults GHz, MA), `!`
  comments, one line per frequency (S11 S21 S12 S22 pairs), ascending; noise data ignored. Refused: another parameter
  kind or impedance, Touchstone 2, a malformed line. 2–2001 points.

**Reference impedance** (`reference_ohm`, default 50 Ω), last: both ports' parameters as they are in a system of that
impedance, S' = (S − ρ)(1 − ρS)⁻¹ with ρ = (Z − 50)/(Z + 50). It needs the same channels as the fixtures. Markers, the Smith
chart and a Touchstone export then count with it.

A change restarts averages and holds. The provenance carries `port_extension`, `fixtures` and `reference_ohm` when they went into the data.

## Trace processing

- **Frames used.** Complete, without a `y` axis, settings sequence not below the current one. Any other frame goes to
  the client unprocessed (without `measure`) and leaves the state as it is.
- **Restart.** A trace also restarts when a used frame differs from the previous in what it depends on: x axis (unit,
  form, count, start/stop or points), source channel (id, unit, complex) or provenance (every `shapes_data` value, so
  any window, RBW or unit change).
- **Average.** Linear power p per point, `avg += (p − avg) / min(k, N)` for the k-th frame since the restart: the plain
  mean up to N frames, then exponential with weight 1/N.
- **Hold.** Largest or smallest value since the restart, per point.
- **Sweep counter.** The first frame counts 1 frame and 1 sweep; each later one 1 frame and the rise of
  `device_sweep_count` (or else of `sequence`) sweeps.
- **Units** (channel `unit`):

  | Unit | To power p | Back |
  | --- | --- | --- |
  | starts with `dB` (`dBm`, `dBµV`, `dBmV`, `dBFS`, `dB`) | 10^(v/10) | 10·log10(p) |
  | `W` | v | p |
  | `V` | v² | √p |
  | anything else | v (plain mean) | p |

- **Complex channels** average as vectors (re and im, the same weights); a hold keeps the point of the largest or
  smallest magnitude.
- **Device trace modes.** Layer 2 and the device's own trace mode are independent. A provenance with a device mode other
  than `clear_write` is named in the result (`on device …` in the UI), and a noise marker reads it.

## VNA formats

An S-parameter channel holds complex values (re, im back to back, unit `""`). With Γ the point's value, Z0 = 50 Ω:

| Format | Value | Unit |
| --- | --- | --- |
| `logmag` | 20·log10\|Γ\| | dB |
| `mag` | \|Γ\| | "" |
| `phase` | arg(Γ), −180…180 | ° |
| `unwrap` | arg(Γ) continuous across ±180° | ° |
| `re`, `im` | re(Γ), im(Γ) | "" |
| `swr` | (1+\|Γ\|)/(1−\|Γ\|), +∞ at \|Γ\| ≥ 1 | "" |
| return loss | −20·log10\|Γ\| | dB |
| Z | Z0(1+Γ)/(1−Γ): R, X, \|Z\| | Ω |
| Y | 1/Z: G, B, \|Y\| | S |
| `delay` | −dφ/dω, [Group delay](#group-delay) | s |

The server computes the formats of marker readouts, limit lines, ripple tables and the delay and unwrap arrays; the
browser draws Smith and polar from re/im and log mag itself.

### Group delay

τ = −dφ/dω by finite difference of the unwrapped phase between the points `aperture` either side (fewer at the ends), or,
for an aperture in Hz, between the first and last point within ±aperture/2. `delay_aperture` with `delay_aperture_unit`
`pts` (default, ±2; an integer ≥ 1) or `hz` (refused wider than the last frame's span; narrower than one step is clamped
to ±1 point). A non-ascending axis gives NaN. An S-parameter stream processes with the default settings, so its frames
carry `delay` and `unwrap` (one array per channel, six significant digits) before the client changes anything.

### Smoothing

A trace's `smoothing`: a moving average over 0–100 % of the span (default 0, off), `h = round(smoothing/100·(count−1)/2)` points
either side, clipped to the trace, on the complex points as vectors. A trace whose phase turns a lot within the aperture
partly cancels and reads lower — that is complex smoothing. It runs after trace processing, before the measurement,
math, markers, limits, ripple and delay; a memory stores the smoothed trace.

## Time domain

With `time_domain.mode` other than `off`, layer 2 transforms every complex channel of the processed frame, after trace
processing and before smoothing; a gate replaces the channel's S for every later step. A refused transform or gate
computes nothing and says why in `time_domain.reason`.

- **`bandpass`**: windowed spectrum, zero-padded to a power of two ≥ max(4·N, points), inverse FFT; the result is the
  linear magnitude (unit `""`), resolution about 1/span, within 0.25 % of the peak between samples. An impulse of delay
  τ appears at t = τ.
- **`lowpass_impulse` / `lowpass_step`**: needs a harmonic grid (start = step within 1 %), else refused; a LibreVNA
  cannot sweep from 0. The DC point is extrapolated from the first two samples (magnitude linear, ≥ 0; phase linear,
  snapped to a multiple of π, since DC is real). Spectrum: harmonics 1…N plus conjugate mirrors, zero-padded to ≥
  max(8·N, points). Result real, ρ units (1 = full reflection); the step is the cumulative sum of the impulse.
- **Window**: `rect`, `hamming`, `hann` or `kaiser` (`kaiser_beta`, default 6). The result is normalised by the sum of
  the weights, so |S| = 1 peaks at 1 for any window.
- **Time axis**: `start`, `stop` (s; default 0 to the alias-free range 1/Δf), `points` 2–10001 (default 1001). The grid
  may start down to −1/(2Δf) (negative times by periodicity). Outside that range: refused. Too few points show a peak
  that falls between them as a low one.
- **Distance**: `velocity_factor` (0 < vf ≤ 1): t·vf·c/2 for a reflection, t·vf·c for a transmission.
- **Gate** `{on, start, stop, shape, type}`: a window on the unwindowed response (no transform window distorts the gated
  S), transformed back to frequency. `shape`: `rect` (hard edges, rings in frequency), `normal` (1 over the interval,
  tapered by a Kaiser half-window, β = 6, of half its width beyond each edge) or `wide` (of its whole width); `type`
  `bandpass` keeps, `notch` removes. It may start below 0. `stop ≤ start` or outside the range is refused.
- **Distance to fault** (`bandpass`, reflection channel): maxima at or above `dtf_threshold` (dB re full reflection,
  default −30) inside [max(start, 0), min(stop, 1/Δf − 3/span)], up to 10, highest first, in `time_domain.faults`. A
  maximum within 10/span of a stronger one is its window sidelobe unless above that window's peak sidelobe level (rect
  −13.3 dB, hamming −42.7, hann −31.5, Kaiser −13.3 − 5.1·β, + 0.5 dB), also across the grid's wrap. Each is refined by
  a parabola (distance within 1 cm, level within 0.05 dB).

NaN points are treated as 0 with a warning. Cost per channel of 4501 points, Debug build: about 6 ms band-pass, 11 ms
low-pass, 15 ms with a gate.

## Memories

Every trace has memories 1–4, per client and stream; not persistent (save to a file to keep one across a reload).

- **Store** (`measure.store`): the trace's channel of the last processed frame (after averaging, hold and smoothing,
  before math; the device's frame if none was processed) with provenance, time and the trace's mode. Refused for a blank
  trace, before the first frame and for a trace that delivers no channel. Storing while the math uses it is allowed.
- **Clear** (`measure.clear`). Which memories are drawn is the browser's choice.
- **Save/load**: one binary frame message ([protocol](protocol.md#binary-frames)) whose `measure` header holds
  `trace_mode` and `delay`; the round trip is byte-exact. A file without the header loads as `clear_write`.
  `measure.load` refuses a non-frame, another `stream`, channels that do not match the stream's (id, unit, complex), a
  2-D frame, a mode not among `clear_write`, `average`, `max_hold`, `min_hold`, `view`, or a `delay` that is not an array
  of arrays. The device id in the file is ignored. Of a file with several channels the trace takes its source's, or else
  the first. An S-parameter trace also loads a Touchstone file of one or two ports and takes its own parameter.

## Trace math

A trace's `math` replaces its values after its own processing and smoothing; markers then evaluate on the result:
an operation, then `T<n>` (another trace) or `T<n>M<k>` (memory k of any trace), such as `-T2` or `/T1M1`.

| Channel | `-` | `+` | `*`, `/` |
| --- | --- | --- | --- |
| dB, `W` or `V` | difference of the levels, in `dB` | powers added (−10 + −10 dBm = −6.99 dBm; 3 V + 4 V = 5 V) | refused |
| complex | difference | sum | product; ratio (against a stored through: the uncalibrated normalisation) |
| plain | difference of the values | sum | refused |

The **offset** (dB) is added last, also without a math: to a level, or to the magnitude of a complex value. A plain
channel takes none. A math that does not apply leaves out the offset too.

The frame keeps the live x axis and provenance. The memory's x axis (unit, form, count, start/stop or points) must equal
the frame's exactly; only a memory read from a Touchstone file is interpolated (real and imaginary part, no value outside it). The other side must be of the same unit and kind. A math that does not
apply is named in the trace's `math_reason`. A memory stored with `generator.output` true applies only while the settings
both carry are unchanged (a tracking-generator normalization: store with a through, show live − memory).

### Markers on a memory

A marker with `memory` 1–4 is evaluated on that memory of its trace, with the memory's provenance and stored mode. Without a
memory: not found. `of` must name a marker on the same place; a `reference` elsewhere leaves the marker found without
`dx`/`dy`.

## Markers

A marker is evaluated on every used frame, on one [trace](#traces) (`trace_no`, default 1) or on one channel
(`channel`, which wins). Markers are listed in order and refer only to earlier ones.

| Kind | Placed at |
| --- | --- |
| `x` | the point nearest `x`; `out of window` outside the range |
| `peak` | the highest point; on a plateau the middle of the first highest run |
| `min` | the lowest point, likewise |
| `next_peak` | the next peak below marker `of` (peaks ordered by level, then x, standing out by the excursion) |
| `peak_left`, `peak_right` | the nearest peak left or right of `of` that stands out by the excursion |
| `ndb` | the two points `db` below marker `of`, searched outward, linearly interpolated; both must exist |
| `noise` | the point nearest `x`, fixed; reads the [noise density](#noise-marker) |

- **Peak chain.** On one trace the tracking `peak`/`next_peak` markers chain in list order: each further one becomes a
  `next_peak` of the previous, so no two sit on one peak. A disabled marker leaves the chain but can still be `of`.
- **Peak excursion** E (dB, default 6): a maximum stands out when on each side with points the level falls E below it
  before rising above it. `peak` ignores it; E = 0 counts every maximum.
- **Track.** Search markers track by default. A non-tracking one is searched until first found, then stays at that x
  until `measure.set` changes it. A marker placed or dragged on the plot is fixed.
- `peak`, `min` and the next/left/right peaks are refined by a parabola through the dB values of three points (not at a
  trace edge or plateau). They and `ndb` warn `point spacing above RBW / 2`,
  the peaks not under a peak detector, which holds the highest level between the points.
- **Delta.** With `reference`: `dx`, and `dy` in dB (plain difference for units other than dB, `W`, `V`).
- **Levels** compare in dB (10·log10 for `W`, 20·log10 for `V`, 10·log10(re² + im²) for complex).
- A complex marker is placed by magnitude, reports `re`, `im` and every format in `formats`, without interpolation.
- A marker whose `of` is not found or is on another channel is not found.

## Noise marker

Reads `y` (the level) and `noise`, the density in the channel's unit per Hz, by the [noise density
rule](#rules-that-are-fixed). RBW (`spectrum.rbw`), ENBW ratio (`spectrum.enbw_ratio`) and detector (`trace[n].detector`
for `trace[n]`, else `detector`) come from the provenance; the mode is that of the marker's trace or memory. A plugin
that knows the ratio sends it with every trace; without it densities use 1 and warn (0.27 dB at a ratio of 1.065). No
density, with a warning, for: no RBW, another detector or averaging domain, a device average, a held trace, a complex
channel or a plain unit. The FSH's own noise marker averages the pixel and four each side; this one reads a single
point, whose spread is several dB with the `sample` detector.

There is no layer-2 frequency counter: the refined peak's x is the same number. A counter is a device result (the FSH's
`frequency_counter` action, [fsh.md](plugins/fsh.md)).

## Spectrum from IQ

For an `iq` stream layer 2 computes the trace stream `<stream>.spectrum` (`measure::IqSpectrum`), which behaves like a
device's trace.

- **FFT** without overlap, `N` samples; window `rectangle`, `hann`, `blackman_harris` (default) or `flat_top` (ENBW 1,
  1.5, 2.00, 3.77 bins). RBW = ENBW·rate/`N`; automatic `N` = 4096, a requested RBW gives the nearest larger size with
  factors up to 11, 64–65536; the frame says the RBW that ran. A burst shorter than an FFT at its edge reads low.
- **Updates** at most 30 per second of stream time, each the power mean (`average`) or bin maximum (`peak`) of every
  FFT of its interval.
- **Level.** A tone of amplitude `A` reads `20 log10 A` dBFS (unit `""`), or `20 log10 A + 10` dBm for unit `V`
  (50 Ω). Scalloping up to 3.92 (rectangle), 1.42 (Hann), 0.83 (Blackman-Harris), 0.01 dB (flat top). Noise density is
  the level minus `10 log10(RBW)`; `fft.enbw_ratio` is 1.
- **Axis**: absolute Hz, `center − rate/2 + i·rate/N`.
- **Restarts** on a `gap`, a jump of `sequence` or stream time, a new settings sequence, rate or center; a lost block
  marks the next frame `gap`.
- **Provenance**: the IQ block's without the device's RBW, detector and trace settings, plus `fft.rbw`,
  `fft.enbw_ratio`, `fft.detector` (`average` is `rms`), `fft.window`, `fft.size`, `fft.averages`.
- About 135 MS/s on one core at 4096 points (Release, [benchmark](development/building_and_testing.md#benchmark));
  clients with equal settings share the computation.

## Views of IQ over time

For an `iq` stream layer 2 also computes `<stream>.time`, `<stream>.constellation` and `<stream>.ccdf` (`measure::IqView`), and
with a [demodulation](#demodulation-of-iq) `<stream>.demod` and `<stream>.audio`. Clients with equal settings share it.

- **Settings** (`iq_view`): `source` (channel; default the first), `span` (one capture; 0: 5 ms; at least 16 output
  samples, at most 10 s), `offset` of the channel filter from the center (±rate/2), `bandwidth` (0: none; else 1/1000 to
  0.8 of the rate). Out-of-range values are clamped.
- **Channel filter**: mix down by the offset, Kaiser-windowed sinc low-pass, 60 dB stop band. Output rate R/D with
  D = max(1, floor(R/2B)); pass band ±B/2 flat within 0.02 dB.
- **Time frame**: `x` in s from the first sample; channels `i`, `q`, `amplitude`, `level` (dBFS or dBm), `frequency`
  (Hz from the offset), `phase` (unwrapped, starting within ±180°).
- **Envelope**: up to 2000 output samples are sent sample by sample; longer captures as 1000 buckets of the smallest and
  largest value per channel, `x` being bucket positions.
- **Constellation**: complex channel `iq` with at most 4096 samples spread evenly.
- **CCDF**: `x` 0 to 20 dB above the average power in steps of 0.1 dB, channel `ccdf` the % of the capture's samples
  above it; `info` `ccdf.average` and `ccdf.peak` in `ccdf.power_unit`, `ccdf.papr` in dB. Counted from all output
  samples, only while a client watches it. A capture of N samples says nothing below 100/N %.
- **Timing**: at most 30 captures per second; a longer capture is delivered when full. A capture never spans a gap or a
  change of settings, rate or center.
- **Provenance** adds `iqv.span`, `iqv.offset`, `iqv.bandwidth`, `iqv.rate`, `iqv.samples`; `info` carries the limits
  `iqv.span_min`, `iqv.span_max`, `iqv.offset_max`, `iqv.bandwidth_min`, `iqv.bandwidth_max`.
- **Cost** (MS/s of input, one core, `bench/bench.cpp`): about 115 at full rate with an offset, 280 with a 1 MHz filter
  at 61.44 MS/s, 70 with 20 MHz, 60 with the widest filter (no margin over 61.44 MS/s).

## Demodulation of IQ

`iq_view.demod` (`am`, `fm`, `pm`; default `off`) demodulates each capture from the filtered samples. Numbers come from
all output samples (at most 2^21 per capture), computed only while a client watches `.demod` or `.audio`.

- **Signal**, z[n] the filtered sample, fs the output rate. AM: m = 100 (|z| − A)/A %, A the fitted carrier amplitude.
  FM: f[n] = arg(z[n] z*[n−1]) fs/2π, minus f0 + f1 t. PM: the running sum of the phase steps, minus p0 + p1 t + p2 t².
- **Carrier removal**: the carrier terms and one sine at the modulation rate are fitted together by least squares; only
  the carrier terms are subtracted.
- **Rate**: the strongest line of the Hann spectrum of the envelope (AM) or f[n], refined by a sine fit; a tone needs
  50× the mean bin power and more than 0.01 % AM, 1e-5·fs FM or 0.001 rad.
- **Filters** (off by default): `high_pass`, `low_pass` (second-order Butterworth, forward and backward), `deemphasis`
  50 or 75 µs (FM). Numbers and spectrum skip their settling time.
- **`info` numbers** (`demod.<name>`), d the filtered signal:

| Name | Formula |
| --- | --- |
| `peak_pos`, `peak_neg` | max d, −min d (%, Hz or rad) |
| `half_peak` | (max d − min d)/2 |
| `rms` | sqrt(mean d²) |
| `rate` | the tone's frequency in Hz |
| `carrier_error` | carrier frequency from the filter offset: AM arg(Σ z z*[n−1]) fs/2π, FM f0, PM p1/2π |
| `carrier_power` | AM 20 log10 A, else 10 log10 mean \|z\|²; dBFS, or +10 dBm for V (`demod.power_unit`) |
| `sinad` | 10 log10(Σ(d−c)² / Σ(d−c−s1)²) dB, c the constant and s1 the fitted sine |
| `thd` | 100·sqrt(A2² + … + AK²)/A1 %, harmonics K ≤ 10 below fs/2 |

- **No numbers**: `no carrier` (no tone and a non-constant envelope, mean|z|⁴/(mean|z|²)² ≥ 1.5): only `carrier_power`.
  Fewer than two periods of the tone in the capture: only `carrier_power` (and AM `carrier_error`). Carrier without tone:
  residual peaks and RMS, no `rate`, `sinad`, `thd`.
- **Warnings** (`demod.warning`): the above, `overload`, and `the filter is narrower than the signal needs (Carson: …
  kHz)` when the bandwidth is below 2f (AM), 2(Δf + f) (FM) or 2(Δφ + 1)f (PM).
- **Frames**: `.demod` channel `demod` (`%`, `Hz`, `rad`) with the time envelope; `.audio` channel `demod` (`dB%`,
  `dBHz`, `dBrad`) against Hz, Hann spectrum up to the filter bandwidth or 4× the low-pass, at most fs/2 and 8192
  points (each the bin maximum). Provenance adds `iqv.demod`, `iqv.low_pass`, `iqv.high_pass`, `iqv.deemphasis`.
- With a 200 kHz filter and FM, one core processes 61.44 MS/s about twice as fast as it arrives.

## Measurements

One measurement per stream (`id` with its fields, [protocol](protocol.md#measurements)). `measure/src/methods.cpp` holds one
table of them: what each takes (fields with their ranges and defaults), shows (its rows), needs and computes. The settings
check, `measure.methods` and the web UI's forms read that table; only rules across fields are code. Each reads the processed frame's first
channel (the lowest non-blank trace) before the math, needs a dB, `W` or `V` unit, and, except `cable_loss`, `filter`
and `compression`, the provenance's `spectrum.rbw`. `burst`, `gate` and `am` need a zero span (x in s); the others need a spectrum. Their
envelope is filtered by the RBW and read by the detector, so edges faster than about 1/RBW are not resolved.

**Noise gate** (`harmonics`, `toi`, `peak_table`): the gate is the median of the trace plus 5 times its scatter below the
median, at most 15 dB; where signals fill most of the trace (the scatter is over 10 dB) it is 15 dB above the low points.
A trace under 10 points has none. A harmonic or IM3 product is measured only above the gate and 10 dB above the floor,
else it is a bound.

**Steadiness.** What the frame before showed stays until it is 3 dB past the limit it came by: a bound, a harmonic's or
tone's presence, a row of the peak table and of `spurious`, and a row's place, which it loses only to a row over 3 dB
higher (phase noise bounds: 1 dB). Settings changes and `measure.reset` forget it.

**Rows.** A result has a headline and rows, the same rows in the same order for the same settings. A row without a value
says why; the empty places of the peak table and of `spurious` are the only ones without a reason.

**Verdicts.** A row with a limit has `margin` = limit − value in dB (`obw`: in x), negative fails. A level over
its limit fails at once; it passes again only 1 dB (`obw`: one point spacing) under the limit, so that a level at its limit
on an averaged trace does not alternate. A bound, or a part that was not seen whole, decides one way only. The result's
`passed` is false with any failure, true when every limit passes, else absent. `channel_power` and `obw` take one `limit`,
`aclr` one per adjacent pair, in dBc or (`unit` `abs`) in the channel's unit.

**Limit** (the segments of `sem`, the ranges of `spurious`): `start`…`stop` counted `from` x itself (`zero`), from the
`carrier`, or from the carrier in channel widths (`width`); `side` `both`, `lower` or `upper`; `level`, sloped linearly to
`level_stop`; `unit` `abs` or `dBc`; `bandwidth`, what the level is per (absent: the RBW).

| `id` | Computes |
| --- | --- |
| `channel_power` | power over `start`…`stop`: Σp·spacing/(RBW·ENBW), as in every band power here; `density` = level − 10·log10(stop − start) per Hz; a window partly outside the span warns and has none (`aclr`, `cnr`: warn) |
| `aclr` | main channel `start`…`stop`, 1–4 `adjacent` {`offset` from the main centre, `bandwidth`}; each side's power and ratio in dBc, the headline the worst ratio; a side not wholly in the span has none and gives a warning |
| `obw` | `percent` (default 99): edges where the sum from each end holds (100 − percent)/2; `db_down` (default 3): edges that far below the peak, interpolated; headline the width, rows the edges, the centre and its offset from the span's middle |
| `cnr` | C = carrier power in `start`…`stop`; noise band at centre + `noise_offset`, `noise_bandwidth` wide, not overlapping; N0 by the noise rule; C/N = C − N0 − 10·log10(stop − start), C/N0 = C − N0 |
| `noise_figure` | the noise density of `start`…`stop` (as for `cnr`) minus `gain` minus -173.975 dBm/Hz (290 K), needs dBm; see [below](#noise-figure) |
| `harmonics` | fundamental given or the highest point; `count` 2–10 (default 5) searched at n·f0 ±`window`; levels in dBc; `outside span` where not covered; bound `max`: in the noise, not counted in THD; no fundamental above the gate: `no signal above the noise` |
| `toi` | tones `tone1`, `tone2` or the two highest peaks; IM3 at 2f_lo − f_hi and 2f_hi − f_lo, read ±`window`; per side P + (P − P_IM3)/2, `value` the mean of the measured sides; peaks are ordered by frequency. A product in the noise reads at least the floor and makes its side a lower bound; the headline is one when no side is measured; no two tones above the gate: `no two tones above the noise` |
| `peak_table` | maxima above the excursion and `threshold` (absent: the noise gate), by level, first `peaks` (1–100, default 10); the row `threshold` is the one in use |
| `burst` | on/off threshold `db` (default 3) below peak or absolute `threshold`, 1 dB hysteresis; burst power (mean linear over on-periods), off level, 10–90 % rise and fall, width, period, repetition frequency, duty cycle (the last three need two complete bursts; a burst touching the window edge is excluded); refused if the burst is not `db` above the off level |
| `gate` | mean linear power, peak and minimum inside `gate_start`…`gate_stop` (default: the window) |
| `am` | m = (Vmax − Vmin)/(Vmax + Vmin) of the voltage envelope; the frequency from rising mid-level crossings (hysteresis of a tenth of the span) |
| `compression` | `s21`/`s12` over the power: the input level where the gain is `drop` (1 dB) lower; see [below](#compression) |
| `filter` | the first of `s21`, `s12` over the frequency: from the highest point outward to the edges `db_down` (3) lower, interpolated; both edges make a bandpass (headline its bandwidth, rows centre and Q = centre / bandwidth), one a lowpass or highpass (headline the edge); insertion loss at the highest point |
| `cable_loss` | reflection `s11`/`s22` only: one-way loss = −10·log10\|S11\| dB over `start`…`stop` (both 0: all), the loss at both ends, per metre with `length` |

CNR's noise level is the power average of the noise band. A window that holds no point gives no result and says so.

Three more work on a spectrum in a dB unit (phase noise: any level unit):

| `id` | Computes |
| --- | --- |
| `phase_noise` | L(f) in dBc/Hz around `carrier` (or the highest point), refined by a parabola |
| `sem` | emission mask: per segment the smallest margin (limit − level) and its frequency |
| `spurious` | peaks above the limit less `margin` in the ranges, smallest margin first |

**Phase noise.** L = the [noise density](#rules-that-are-fixed) of the mean power within ±10 % of the offset (at least the
nearest point) minus the carrier level; a mean over several single samples needs no correction. `sides` `both` averages the
two sidebands (one, where the span holds only one), `better` takes the lower. No value below 3 RBW or outside the span.
The floor is the lower mean of the span's two outer tenths: a value within 3 dB of it is an upper
bound, since the analyzer's own noise cannot be told apart. The **RMS jitter** is √(2·∫L df) between `int_start`
(default 3 RBW) and `int_stop` (default: the farthest offset both sides cover), in degrees and as time at the carrier;
a bound when the mean there is within 3 dB of the floor. The integral takes in AM noise and spurs. `curve` is L(f) in
20 steps a decade. Points farther apart than the RBW draw a warning: the carrier may read low.

**Phase noise limits.** A row of `offsets` may have a `limit` in dBc/Hz. The limits form a line, linear in dB over
log f between neighbouring limited offsets (the strictest of a repeated one) and not extrapolated. Judged are the limited
offsets and the `curve` points between them: margin = limit − level. A level under its limit passes; above it fails,
except an upper bound, which decides nothing. A limited offset without a value decides nothing either. The row `worst` is
the smallest margin among the judged ones.

**Mask.** Each segment is a limit; its row is its worst point. A level is the point as read (per RBW), or with a
`bandwidth` above RBW·ENBW the power in that bandwidth around it, the window staying inside the segment. Powers are
integrated as Σp·spacing/(RBW·ENBW). `dBc` is against the channel power of the carrier window (as `channel_power`) or, with
`reference` `peak`, against the window's highest level in the segment's bandwidth. A limit given in dBc and in dBm is two
segments over the same range; the smaller margin counts. No noise correction applies.

**Spurious.** A peak must stand out by the stream's excursion, lie in a range (the first that holds it) and farther than
`exclude` from the carrier (absent: 2.5 times the channel `width`). A spur's label names its range and, within the RBW of
a multiple of the carrier, its harmonic. The row `found` counts all; the first `peaks` are listed.

### Noise figure

Whatever is before the input ends in 50 Ω at room temperature, and the reading is in dBm: a spectrum analyzer's own, or a
[level calibration](#level-calibration) and then as exact as that. Without `gain` it is the receiver's own noise figure.
With a device of known `gain` in front it is that of both; `receiver_nf`, measured first without the device, takes the
receiver's part out (Friis): F = 10^(NF/10) − (10^(NF_receiver/10) − 1)/10^(gain/10). Signals in the window count as
noise.

### Compression

The small-signal gain is the median gain of the lowest quarter of the levels, at least 3 points. Looked at from the top
level down, the point is where the gain comes back above that minus the drop, linear between two points; a single low
point further down does not count. `compression` is for a network analyzer's power sweep and offered there alone, a `response.run` over the level
([protocol](protocol.md#response)) applies the same rule to a generator and a receiver.

## Runs

A measurement run ([protocol](protocol.md#measurement-runs)) takes its steps in the profile's order. Judging is in dBm.

**Windows.** A step's range counted from `carrier` or `band` gives one window on each side, one where they touch. A sweep
takes the RBW of the step. Where its points are farther apart than half the RBW the run asks for more points, and where
the device has too few, sweeps the window in up to 1000 parts with the RBW held. An automatic VBW is set from `vbw_ratio`.

**Judging.** A point is held to every limit over it, the smallest margin counts. A limit is per its `bandwidth`, without
one per the RBW the step asks. Above the RBW taken, the power in that bandwidth around the point is judged, the window
staying inside the limit: a limit as wide as its bandwidth gives one value, as for adjacent channel power. Where the RBW
taken is wider, a point less than 6 dB over the mean of the 10 RBW around it is noise and is corrected by
10·log10(bandwidth / RBW); a discrete tone is not. A limit in dBc is against the channel power of the `power`
step. The run combines the `sweeps` of a step (maximum, or mean of the power). A level passes at its limit and fails
over it, without the hysteresis of a live result: a finished step is judged once.

**Emissions.** Peaks that stand out by the stream's excursion and lie less than the remeasure step's `within` under their
limit or over it, and the worst point where no peak stands for it; at most 32 a window, one within an RBW of a multiple
of the carrier marked as its harmonic. A sweep step passes when its windows were swept whole and no point is over a
limit; while its emissions wait for the remeasure step it has no verdict.

**Occupied bandwidth.** An `obw` step takes the edges outside of which (100 − `percent`) / 2 of the power lie, as
`obw` of the live measurements does.

**Remeasure.** Each emission is measured again with the step's conditions: in zero span where asked and the device has
it (the peak with a peak detector, else the mean power of the sweep), else a sweep ten RBW wide around it. The RBW is the
step's, else the limit's `bandwidth`, else the prescan's. The final level replaces the prescan's in the verdict.

**Warnings.** A step tells an input near or above its maximum, an overload, an uncalibrated sweep, a window not swept
whole, a detector or setting the device lacks, and noise less than 12 dB below the limit.

## Profiles of the standards

`server/profiles/*.json`, one file per standard and version, each a list of [profiles](protocol.md#profile).

| Standard | Versions | Tests |
| --- | --- | --- |
| EN 300 220-2 | V3.3.1, V3.2.1, V3.1.1 (the latter two with the limits of EN 300 220-1 V3.1.1) | spurious transmit and receive, out of band (OCW above 25 kHz), band edge, adjacent channel power (OCW up to 25 kHz), occupied bandwidth |
| EN 300 328 | V2.2.2, V2.1.1 | spurious transmit and receive, out of band, occupied bandwidth |
| ITU-R SM.329 | SM.329-13 | spurious: category A, category B short range and land mobile |

They check the limits conducted, as pre-compliance: the operator puts the device under test into its mode and channel
(highest power, test signal), enters carrier, width and band, and corrects cable and antenna with the level offset. Not
done: radiated measurement and substitution, extreme conditions, several channels, hopping, sums over antenna chains, the
standards' measurement uncertainty.

## Limit lines

Up to 8 per stream, evaluated on every used frame: `id` (unique), `name`, `kind` `upper`/`lower`, at least 2 `(x, y)`
points (x ascending; equal x is a vertical step), `interp` `lin` or `log`, `unit`, `format` (a VNA format, default
`logmag`, for complex channels), target `channel` or `trace_no`, and for a relative line a `reference` (`ref_level` or
a marker id).

- The line is interpolated at trace points inside its x range, never extrapolated. Margin = line − level (upper) or level
  − line (lower); negative fails. Per line: pass/fail, worst margin and x, failing ranges (up to 32). A skipped line
  (unit, format, trace or range) carries a reason and no verdict; the report fails if any line fails and passes only if
  all evaluated and pass.
- Real channels compare only in the line's unit. Complex channels compare in `format` (`unit` must be that format's);
  a format other than `logmag` on a real channel is refused. `swr` = +∞ counts and fails upper lines; other non-finite
  values do not take part.
- A relative line's y are dB offsets: from `ref_level` in the provenance (`spectrum.ref_level`), or from a marker's point
  (x and y both offset). It ignores `format`, compares log mag dB, and is skipped on linear units.
- **State** of each piece of a limit line (between two points of a line; a segment's window of `sem` and `spurious`; a
  limit in a window of a run), from the smallest margin of its points: `fail` below 0, `close` below 6 dB (in a run: the
  remeasure step's `within`), else `pass`; none where nothing is judged. A live line holds it: a better state returns
  only 1 dB inside its threshold, a worse one comes at once. A unit that is no dB has no `close`.
- **`stop_on_fail`**: a failing verdict writes `false` to the `spectrum.continuous` parameter (when writable and true).
  It is layer 2's only write to a device.

## Ripple limits

Up to 8 tables per stream: `id`, `name`, `trace_no`, `format`, 1–64 bands `{f1, f2, max}` (`f1 < f2`, inside the last
frame's span). A band passes when the peak-to-peak of the format values inside [f1, f2] is at most `max` (an `swr` of
+∞ fails it); a band without points has no verdict. A table passes when all evaluated bands pass. On a real channel only
`logmag` applies. Import and export: [protocol](protocol.md#ripple-files). A ripple fail does not stop the run.

## Input warning

For a device with the read-only `max_input_level` (tag `device.max_input_level`, dBm, the damage level), the server
takes the highest value of the **raw** frame's real `dBm` channels and adds `input_warning` `{state, level, max}` to the
header: `over` at or above the maximum, `near` within 10 dB below. Points within 1.5 RBW of 0 Hz do not count: an analyzer
shows its own oscillator there. Signals outside the sweep window are not seen.

## Level calibration

For a receiver reading dBFS: dBm = dBFS + K(f, gains), per receiver and antenna (`measure/src/level.cpp`, the protocol in
[protocol](protocol.md#level-calibration)).

- K at the reference gains is measured at frequencies on a log grid and interpolated linearly in dB over log f.
- Every gain element (`gain.<element>`, else `gain`) is stepped with the others at the reference; the measured change of
  the reading, not the nominal one, is subtracted, interpolated over the value and over log f. The frequencies of the steps
  are chosen as for K, by midpoints, up to a limit: a feature narrower than their spacing is read wrong around it.
- Each point is checked with a 10 dB step of the generator, which finds compression in the generator or the receiver.
- A flagged point is stored but not used. Nothing is extrapolated, in frequency or gain. A channel turns to dBm only when every point of the frame is covered for the
  receiver, antenna and gains of the frame's provenance; otherwise it stays dBFS and the state says why.
- It is applied to every dBFS channel of a 1-D frame (device spectra, spectra from IQ, level views of IQ, a level over time
  at the received center), ahead of transducers and every other layer-2 step, so markers, limit lines (their unit must be
  the trace's) and traces are in dBm. IQ samples and the overload flag stay in full scale; a recording names the calibration and K at its
  start ([protocol](protocol.md#iq-recordings)).
- The tone is read off the IQ stream through a flat-top window, a quarter of the sample rate from the center.

## Calibration

VNA error correction from a LibreCAL or a mechanical kit. `measure/src/calibration.cpp` holds the math only (raw sweeps
and coefficients, no I/O); the server drives the devices and corrects frames ([protocol](protocol.md#calibration)).

A standard is a table of its actual S-parameters over ascending frequencies (S11 for a reflection; S11 S21 S12 S22 for a
through, port 1 being the lower box port), re and im interpolated linearly, undefined outside.

### Kits

`measure/src/kit.cpp` computes a mechanical standard (the offset-line model of Agilent AN 1287-11) referred to
Zr = 50 Ω; a measured table replaces the model. Offset delay τ, loss δ (Ω/s at 1 GHz), impedance Z0, k = √(f/1 GHz):

- line: γl = α + j(ωτ + α), α = δτk/(2·Z0); Zc = Z0 + (1 − j)δk/(2ω);
- open: C(f) = C0 + C1 f + C2 f² + C3 f³, Γt = (1 − jωC Zc)/(1 + jωC Zc);
- short: L(f) likewise, Γt = (jωL − Zc)/(jωL + Zc); load: Γt = (R + jωL0 − Zc)/(R + jωL0 + Zc);
- reflection: Γ = (ρ + Γt e^(−2γl))/(1 + ρ Γt e^(−2γl)), ρ = (Zc − Zr)/(Zc + Zr);
- through: t = e^(−γl), S11 = S22 = ρ(1 − t²)/(1 − ρ²t²), S21 = S12 = (1 − ρ²)t/(1 − ρ²t²).

The ideal kit has all delays, losses and coefficients 0 and Z0 = R = 50 Ω.

### Terms and correction

One port gives SOL, two to four give SOLT without isolation, solved at each sweep point inside every used standard's
range.

- One port (D, S, R): Γm = D + R Γa/(1 − S Γa), so D + Γa Γm S − Γa Δ = Γm, Δ = D S − R.
- Per driven port i and receiving port j from the through T (port 1 on the driven side, δ = T11 T22 − T21 T12,
  M11 = S_ii, M21 = S_ji, X = M11 − D): load match L = (X(1 − S T11) − T11 R)/(X(T22 − S δ) − δ R), transmission
  tracking Tr = M21(1 − S T11 − L T22 + S L δ)/T21. A through wired in reverse port order is turned around.
- **Unknown through** (`find_throughs`, manual calibration): S11, S22 and S21² = S12² of the through follow from its raw
  sweep and the two ports' D, S, R when a port's load match is its source match and Tr_ij Tr_ji = R_i R_j. The root's sign
  goes on from point to point beside the phase of the kit's through, and the line through these phases ends nearest 0° at
  0 Hz. A step above 60° is refused: more points, or the approximate delay in the kit. The VNA's load match is then
  computed from the found through as from a known one. On a LibreVNA from 10 MHz to 6 GHz the corrected
  S21 stays within 0.2 dB and 2° and S11 and S22 within 0.03, as its load and source match differ by up to 0.05.
- **Through, reflect, line** (`solve_trl`, manual calibration of two ports): M_line M_through⁻¹ as cascade matrices has the
  eigenvectors of a port's error box, which give D and S/R; the reflection, the same unknown one on both ports, and the
  through's S21 S12 = R1 R2 /(1 − S1 S2)² give R up to a sign, the one nearest the kit's short. The through has no length:
  its middle is the reference plane, and the line's impedance the reference impedance. A point counts where the line is 20°
  to 160° longer than the through, modulo 180°, and the widest run of such points is calibrated. The matches are taken as for the unknown
  through, so the same limits hold on a LibreVNA.
- A singular system (equal standards, nothing connected, no transmission) gives no calibration and names the port and
  frequency.
- **Correction**, for each driven port i: b_ii = (M_ii − D_i)/R_i, a_ii = 1 + S_i b_ii; for j ≠ i b_ji = M_ji/Tr_ij,
  a_ji = L_ij b_ji; corrected S = B A⁻¹. Every parameter of the calibrated ports is required (a forward-only sweep is
  left unchanged by a two-port calibration); other ports are untouched.
- Error terms are interpolated (magnitude and phase) between calibration points. A point outside the span, or with a
  singular A, stays raw and the frame stays `uncalibrated`. A non-frequency axis (power sweep, zero span) is corrected
  at the stimulus (start) frequency the server gives.

**Port detection** (as the LibreVNA GUI): raw S_pp with all box ports open, then with box port k shorted; a VNA port is
on the box port with the largest change of S_pp, if above 0.25 (ties: lowest k), else unused. Two VNA ports on one box
port, or none assigned, is refused.

Cost for 10001 points and four S-parameters (Release, one core): 14 ms for the first frame of a grid, 1.7 ms after.

## Results

A client gets its own processed frame with a `measure` header when it has a processing trace, a marker, a measurement,
math, a limit line, a ripple table, smoothing, a time domain or a non-default delay aperture; all S-parameter streams
always do (for `delay`/`unwrap`). The header carries one entry per non-blank trace (number, source, mode, count, "k of
n sweeps"), device trace mode, math, marker readouts, `delay`, `unwrap`, `ripple`, `time_domain`; top-level
`trace_mode`, `average_count`, `count`, `sweeps` mirror the lowest non-blank trace. Readouts travel with their frame,
so a `latest` delivery that drops a frame drops them too. Other clients get the device's frame as encoded once for all.

## Cost

Processing runs in the device's frame event for every frame the runner delivers (so averages include dropped frames),
under the server's manager mutex: one pass over the points per trace, transducer factor, correction step, marker, limit
line, ripple table and complex channel, an FFT per complex channel for the time domain, and one encoding. At 10001
points one processing trace with three markers and math stays within 10 ms per frame; the full port extension and two
1024-point fixtures on four S-parameters cost about 5 ms. A client without settings costs nothing beyond the shared
encoding.
