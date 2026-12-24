# Measurement (layer 2)

Layer 2 computes from frames: markers, trace processing, measurements, and the [VNA formats](#vna-formats),
[smoothing](#smoothing) and [ripple limits](#ripple-limits) of the S-parameter channels, and it holds the math of the
[VNA calibration](#calibration). The split between device and layer 2 is in
[architecture](architecture.md#layer-2-measurement). It runs in the server: the library `measure/`
(`rfbench_measure`, namespace `rfbench::measure`) computes, the server keeps the state and speaks
[the protocol](protocol.md#layer-2), the web UI shows the results ([web UI](webui.md#layer-2)). Nothing in it is
device-specific: it reads the frame, the schema's tags and the provenance.

## Rules that are fixed

- Inputs are frames with provenance (`device_model.md` §6). A function that needs a parameter value takes it from the frame's
  provenance through its tag, never from the current device values. The [input warning](#input-warning) is outside this
  rule: it reads the device's current `max_input_level`, which shapes no data.
- Only complete frames whose settings sequence is at least the one of the last write are used.
- Trace averaging is done in power: convert the level to linear power in the frame's unit, average, convert back.
- Max/min hold detects missed sweeps from `device_sweep_count` when the device has one, otherwise from a jump in `sequence`
  (frames dropped on the way); a gap marks the held trace incomplete ("k of n sweeps").
  Holding or averaging on top of a device hold or average (provenance `spectrum.trace_mode` other than `clear_write`)
  happens only when the user asks, and is labeled.
- Noise density: N = P − 10·log10(RBW · ENBW ratio) + C, with the correction C from the provenance:
  - detector `sample` and no averaging: C = 2.51 dB;
  - detector `rms`, or layer-2 averaging, which runs in power: C = 0;
  - a device average: no result, a warning says that its averaging domain is unknown;
  - detector `peak`, `neg_peak`, `normal`, `auto_peak`, `average_voltage` or `vendor:*`: no result, a warning names the
    detector.
  Layer 2 power averaging keeps the C of its input, except over frames of single samples (detector `sample` without device
  averaging), where the result has C = 0. Without an ENBW ratio
  in the provenance the result uses 1 and carries the warning `no ENBW ratio, using 1`; without an RBW it carries no
  result and the warning `no RBW in the provenance` (the [Noise marker](#noise-marker) reads it).
- Peak interpolation: parabola through the dB values of the peak and its two neighbors; N dB down: linear interpolation;
  both warn when the point spacing exceeds RBW / 2.
- A measurement is a function from frames and its parameters to a result and warnings. It never changes device settings.

## State: per client and stream

Each client keeps its own layer-2 settings and state per (device, trace stream): the [traces](#traces) with their modes,
sources, average counts and math, the peak excursion, the markers, the places of markers that do not track, the running
average or hold of every trace, the memory slots ([Memory traces](#memory-traces)), the
[measurement](#measurements), the [limit lines](#limit-lines) and the [ripple tables](#ripple-limits), the
[smoothing](#smoothing), the [group delay aperture](#group-delay), the [transducer chain](#transducers) and the
[port extension and fixtures](#port-extension-and-fixtures). Two browser tabs on one device
are two users at two screens: one tab's reset or average count never changes what the other sees, and nothing a watcher
does touches the controller's view. The state is dropped when the client unwatches the device or disconnects; the client
sends its settings again after a new watch.

## Traces

Layer 2 holds **traces 1–6** per (client, stream): more than any device delivers on its own — the survey's analyzers
hold one to four (analyzer_features.md §5) — so the traces are layer 2's, and two of them can share one device channel.
A trace has:

- a **source** — a channel id of the stream (`trace[1]`, and on the devices that deliver several, `trace[2]`, …);
  `""` is the stream's first channel. Trace 1 starts with the stream's first channel as its source and `clear_write`;
  traces 2–6 start `blank`;
- a **mode** — `clear_write` (no processing), `average`, `max_hold`, `min_hold`, the processing names of
  [Trace processing](#trace-processing) and of the device model's `spectrum.trace_mode` `tag_value`s, plus `view`
  (frozen at its last result, also a device `tag_value`) and `blank` (hidden and not computed, layer 2's own);
- an **average count** — 2–10000, per trace, used by `average`;
- a **colour slot** — the trace number: the web UI draws trace n in the n-th trace colour.

The per-stream trace mode becomes trace 1's mode: the protocol keeps `trace_mode` and `average_count` as trace 1's
fields (doc/protocol.md#layer-2), and a request that carries them and no `traces` sets trace 1 and leaves traces 2–6
blank.

**Processing** is [Trace processing](#trace-processing) — the power average, the holds, the restart rules, the sweep
counter — run per trace on its source channel, every trace with its own mode, count, counters and held state. Two
traces on the same source with different modes (clear write plus max hold on one channel) need no device trace and are
the cheap way to get both: the device delivers the channel once and layer 2 computes both results. (An enabled device
trace costs the RSA its frame rate — one `SPECTRUM_GetTrace` per trace, rsa.md §2h — so a layer-2 trace on the same
channel is the first choice there.) A trace whose source is a complex channel passes through like any
[complex channel](#trace-processing).

- **View.** A `view` trace shows the result it last computed and stops updating: the last frame processed under another
  mode of that trace is frozen and the frames after the switch to `view` do not change it. A view trace that has
  computed nothing (view from the start, switched from `blank`, or after a `measure.reset`, which clears the frozen
  result) freezes the first
  frame it sees and shows that. The frame a view trace freezes counts in its counters — 1 for one frozen from its first
  frame — and its counts do not advance afterwards; the header entry carries them.
- **Blank.** A `blank` trace is hidden and not computed: it holds no state, delivers no channel and carries no entry in
  the [Results](#results).
- **Restart.** `measure.reset` restarts every trace of the stream; a change of one trace's mode, source or count
  restarts that trace, a switch to `view` freezing its last result instead; the per-frame [restart rule](#trace-processing)
  runs per trace, on its own source channel.
- **A source that leaves the stream.** When its source channel leaves the stream — a device's `trace[n].enabled`
  written off, a schema change (device model §7) — a trace delivers no channel and no header entry and its state is
  cleared, until its source is set again; `measure.set` refuses a source that is no channel of the stream, so a request
  still naming the gone channel is refused. A store from such a trace records its mode and number like any non-blank
  trace: the memory holds the delivered frame, which carries no channel of it.

**Detectors are the device's.** A trace shows the detector of its source channel — the device's `detector` for
`trace[1]`, `trace[n].detector` where the device carries one (rsa.md §4) — and layer 2 never writes the device (the
rule of [Rules that are fixed](#rules-that-are-fixed)); the Traces tab of the web UI shows the device's per-channel
trace parameters beside the layer-2 traces (webui.md#layer-2). The device's own trace mode (`trace[1].mode` of the FSH,
the LibreVNA, the tinySA, the soapy plugin's SDRs and the sim) stays a device parameter, shown and set as the device's,
and the web UI shows a layer-2 trace processed on top of one as its own provenance segment plus the trailing `on device …`
segment (webui.md#layer-2).

**The trigger is per acquisition.** Every trace of a stream comes from the same triggered acquisition, as on the R&S
and Keysight instruments where the trigger belongs to the measurement channel, not to a trace (device model §5
Trigger); the Traces tab carries no trigger control.

**The processed frame.** A client whose layer 2 is active receives, for every used frame, a frame whose channels are
the results of its traces: one channel per non-blank trace, in trace-number order, each carrying its source channel's id
(a source appears twice when two traces share it), and then the stream's channels that no non-blank trace sources, raw
and in schema order — so a channel the views draw without a trace (an S-parameter of a VNA) is still there. The
`measure` header carries one entry per non-blank trace with its counts ([Results](#results)).

## Transducers

A stream carries a chain of up to 8 transducer factors, `{name, enabled, kind, points}`: `name` non-empty and unique,
`points` 2–1024 `[Hz, dB]` pairs with frequencies ascending above 0, `kind` one of

| Kind | For | The level |
| --- | --- | --- |
| `loss` | a cable, LISN or attenuator | plus the factor |
| `gain` | a preamplifier | minus the factor |
| `antenna` | an antenna factor in dB(1/m); at most one enabled | converted to dBµV (50 Ω), plus the factor, unit `dBµV/m` |

The chain corrects the device's frame **before anything else reads it**: holds, averages, trace math, markers, limit
lines, measurements and memory stores all see corrected values. It applies to the real channels of a 1-D frame, at each
point of a Hz axis or, in zero span (x in s), at the center frequency of the provenance (`spectrum.center`). A frame
layer 2 does not process (incomplete, or older than the last write) is corrected too. S-parameter streams take no chain.

- **Interpolation** is linear in dB over log f; the factors of all enabled entries add, each on its own grid.
- **No invented values.** Where any enabled table has no value at a frequency, the point is NaN and draws as a gap,
  with the warning `points outside the transducer tables have no value`. A zero-span frame without a center frequency
  (`no center frequency in the provenance`) and a unit the chain cannot correct — for an antenna factor anything but
  dBm, dBµV, dBmV, dBV, V and W; otherwise anything but a dB unit, V and W (`the transducers do not apply to the unit X`)
  — give NaN everywhere.
- **Consumers of a point without a value:** markers and peak searches skip it (an `x` marker on it is not found, with
  `the trace has no value here`; an N dB down that reaches it finds nothing), and the peak excursion treats it as the end
  of the trace. A measurement whose windows (channel, adjacent, noise or gate; the whole frame for OBW, burst and AM)
  hold such a point is refused with `the trace has points without a value`; harmonics, TOI and the peak table pass over
  such points with the warning `points without a value are skipped`, and a harmonic or IM3 product searched only there
  reads `no value`. A limit line with such a point inside its x range, or a ripple table with one inside a band, gives
  no verdict unless it fails elsewhere (`the trace has no value at points of the line`, `… of the table`).
- **Field strength.** With the unit `dBµV/m`, channel power, ACLR, CNR, TOI and the gated measurement are refused
  (`a power in 50 ohm is not defined for a field strength in dBµV/m`).
- **The reference level** stays the device's: a line relative to `ref_level` is not evaluated while the chain applies,
  and the plots and the waterfall fit their level axis to the corrected data instead of the device's.
- **Changing** the enabled factors' kinds or points restarts the averages and holds; a `view` trace and the memory
  traces keep the values and unit they were computed with.
- A device's own transducer correction (`correction.transducer` in the provenance) stays on and is shown beside this
  chain.

The corrected frame's provenance carries `transducers`, the enabled factors as `name (kind), …` — so the provenance
line, the CSV export header and the memory files name the chain — and the `measure` header carries
[`transducers`](protocol.md#layer-2).

## Port extension and fixtures

An S-parameter stream carries a port extension and up to 8 fixtures. Both move the reference plane of the complex
channels `s11`, `s21`, `s12` and `s22` **before anything else reads them**, in the place where the
[transducer chain](#transducers) corrects a spectrum: smoothing, the time gate and time domain, the formats, group
delay, the measurement, math, markers, limit lines, ripple tables and memory stores all see the moved plane. A frame
without these channels is untouched, the [calibration](#calibration) stays as it is, and a frame layer 2 does not
process is corrected too. The port extension applies first, then the fixtures; each is switched on its own.

**Port extension.** Per port a delay τ (s, one way) and a one-way loss L(f) = DC loss + loss · √(f / f₀) in dB, with
`loss` given at f₀. Port p contributes a_p = 10^(L_p/20) · e^(j2πfτ_p), and S_ij is multiplied by a_i · a_j: a
reflection gets twice its port's share, a transmission the sum of both ports.

**Auto extension.** From the device's last frame, with an open or a short at the end of the port's line: the delay is
the slope of the reflection's unwrapped phase over frequency (least squares, the phase at 0 Hz left free, so an open
and a short need no telling apart: they differ only there), the two losses the least-squares fit of −½ · return loss
against √(f / f_max), answered with `loss_hz` f_max. The unwrap takes every step between neighbouring points the
short way round, so the delay is unambiguous only up to **1 / (4 · Δf)** (Δf the point spacing); a longer line gives
a wrong value that nothing in the data shows. It is refused with fewer than 3 points, without a frequency span, and
when any point's reflection is below −10 dB (`the reflection is not close to total`). The fit changes no setting: the
client sets the values.

**Fixtures.** Per port an ordered list of two-port networks from Touchstone files, each `deembed` (taken off) or
`embed` (added), with `vna_side`, the file port that faces the VNA (the other faces the DUT), and an enable switch.
The entries apply in list order, each at the VNA side of the data as it stands: de-embedding peels networks from the
VNA's plane inward, so the first entry is the one nearest the VNA; an embedded network stands between the VNA and
what the data was before it.

- **All four S-parameters** in the frame: the two-port is computed on wave cascade (T) matrices, port 1's networks on
  the left, port 2's on the right. A point where a matrix is singular — no transmission, S21 = 0 — has no value (NaN).
- **Only `s11`, or only `s22`:** the DUT is a one-port at that port, exact for such a DUT; the other port's fixtures do
  not apply (a warning when the port has none of its own).
- **Any other set** (a forward-only sweep delivers `s11` and `s21`): the fixtures do not apply, the channels keep the
  port extension only, and a warning says why.
- **A file's points** are interpolated linearly in real and imaginary part and never extrapolated: a frequency outside a
  file that applies has no value, with a warning, as with the [transducers](#transducers).
- **Zero span** (x in s) takes the provenance's center frequency; a frame with no frequency is left as it is, with a
  warning.

**Files.** Touchstone 1.1 two-port (`.s2p`): option line `# <Hz|kHz|MHz|GHz> S <MA|DB|RI> R 50` (defaults GHz, MA),
`!` comments, one line per frequency with the frequency and S11, S21, S12, S22 as pairs, frequencies ascending; noise
data after the network data is ignored. Refused with the line number: another parameter kind, a reference impedance
other than 50 Ω, Touchstone 2, a malformed line. A fixture holds 2–2001 points.

**Changing** what is on — a value of the extension, a fixture's points, action, side or order — restarts the averages
and holds as a changed transducer chain does; a `view` trace and the memory traces keep what they were computed with.
The corrected frame's provenance carries `port_extension` and `fixtures`, only when that step went into the data.

## Trace processing

Each [trace](#traces) has a mode: `clear_write` (no processing), `average`, `max_hold`, `min_hold` — the processing
`tag_value`s of the device model's `spectrum.trace_mode` — plus `view`, also a device `tag_value`, and `blank`, layer
2's own. The processing below runs per trace on its source channel.

- **Frames used.** A frame is used when it is complete, has no `y` axis and its settings sequence is not below the
  device's current one (the last write's). A frame not used goes to the client unprocessed (without `measure`, protocol
  below) and leaves the state as it is.
- **Restart.** A trace's average or hold restarts — count and sweep counter back to zero — on `measure.reset` (every
  trace), on a change of that trace's mode, source or average count, and when a used frame differs from the previous
  one in what that trace's result depends on: the x axis (its unit, its form — grid or points — its count, and for a
  grid its start and stop, for points its values), its source channel (id, unit, complex or not) or the provenance
  (window, RBW, detector, level unit and every other `shapes_data` value). A window, RBW or unit change thus restarts
  every trace. Switching a trace to `view` freezes its last result instead of restarting it ([Traces](#traces)).
- **Average.** Per point, the level becomes linear power p by the channel unit, the running mean is
  `avg += (p − avg) / min(k, N)` for the k-th frame since the restart, and the result converts back to the unit. Up to N
  frames this is the plain mean; after N it is an exponential average with weight 1/N, as analyzers do. N is the trace's
  count, 2–10000.
- **Hold.** Per point the largest (`max_hold`) or smallest (`min_hold`) value since the restart, compared in
  the frame's unit (every conversion below is monotonic).
- **Sweep counter.** Per trace: after a restart the first used frame counts 1 frame and 1 sweep. Each later used frame
  adds 1 frame and `device_sweep_count − previous` sweeps when both frames carry the counter and it rose, otherwise
  `sequence − previous`. Frames counted < sweeps counted means sweeps were missed: the result is incomplete, shown as
  "k of n sweeps" (average and hold alike).
- **Units** (the channel's `unit`):

  | Unit | To power p | Back |
  | --- | --- | --- |
  | starts with `dB` (`dBm`, `dBµV`, `dBmV`, `dBFS`, `dB`) | 10^(v/10) | 10·log10(p) |
  | `W` | v | p |
  | `V` | v² | √p |
  | anything else | v (plain mean) | p |

  A dB unit is a power ratio whatever its reference (20·log10 of a voltage is 10·log10 of its square), so dBµV averages
  in power like dBm. Two frames of −10 and −20 dBm average to −12.60 dBm.
- **Complex channels** (S-parameters) pass through trace processing unchanged; averaging a VNA's data is the device's
  (its averaging or IF bandwidth). Their markers work as below.
- **Device trace modes.** Setting a layer-2 trace mode other than `clear_write` is the user's request; when the frame's
  provenance shows a device trace mode other than `clear_write` (the parameter tagged `spectrum.trace_mode`, by its
  option's `tag_value`), the result names it, and the web UI's provenance line shows it as the trailing `on device …`
  segment (webui.md#layer-2). A device
  that holds or averages itself (the soapy plugin's `trace[1].mode`, the sim's) and layer 2 are independent: the device
  panel sets one, the Traces tab the other.
  A noise marker reads the device trace mode of the channel it sits on (that channel's `trace[n].mode`, else the tagged
  parameter).

## VNA formats

An S-parameter channel holds complex values (re and im back to back, unit `""`). **One function in `measure/` maps a
complex point to every format** of the analyzers' display (the survey's "Formats and conversions" row,
[research/measurements.md](research/measurements.md)): with Γ the point's value and Z0 the reference impedance —

| Format | Value | Unit |
| --- | --- | --- |
| log mag (`logmag`) | 20·log10\|Γ\| | dB |
| linear mag (`mag`) | \|Γ\| | "" |
| phase (`phase`) | arg(Γ), wrapped to −180…180 | ° |
| unwrapped phase (`unwrap`) | arg(Γ) unwrapped over the trace, continuous across the ±180° wraps | ° |
| real (`re`), imag (`im`) | re(Γ), im(Γ) | "" |
| SWR (`swr`) | (1 + \|Γ\|) / (1 − \|Γ\|), +∞ at \|Γ\| ≥ 1 — a level that takes part ([Limit lines](#limit-lines)) | "" |
| return loss | −20·log10\|Γ\| | dB |
| Z | Z0·(1 + Γ) / (1 − Γ): R, X and \|Z\| | Ω |
| Y | 1/Z: G, B and \|Y\| | S |
| group delay (`delay`) | −dφ/dω over the aperture, [Group delay](#group-delay) | s |

**Z0 is 50 Ω**: every format takes it as the reference impedance of the S-parameters, and the web UI's Smith chart is
normalised to it like its grid.

Formats are computed where the server produces numbers: the marker readouts — a complex readout carries every format of
its point in its `formats` ([Markers](#markers)) — the limit lines and the ripple tables in their `format`
([Limit lines](#limit-lines), [Ripple limits](#ripple-limits)), and the delay and unwrapped phase arrays below. The
browser keeps drawing the S it already has — Smith and polar from re/im, a view's cursor readout — and the trace views
draw a complex channel at its log mag; the readout corner and the delay and unwrapped-phase views take the server's
values when the frame carries them.

### Group delay

The group delay τ = −dφ/dω, by finite difference over an **aperture** from the **unwrapped** phase: the slope between the
points `aperture` either side of each point (fewer at the ends), or, for an aperture in Hz, between the first and the
last point within ±aperture / 2 of it. The aperture is a stream setting — `delay_aperture` with `delay_aperture_unit`
`pts` (points either side, the default) or `hz` (a frequency span) — and defaults to ±2 points, the views' former
aperture. A point aperture counts whole points either side of each point, so `measure.set` refuses one that is not an
integer of at least 1 with `delay_aperture is not an integer of at least 1`; an Hz aperture wider than the device's last
frame's span is refused at `measure.set` when that frame is known, and one narrower than a single point step holds only
that point, which `group_delay` clamps to ±1 point so the delay stays finite rather than NaN everywhere.

The slope reads the window's two end phases, so it needs an ascending frequency axis that matches the channel: an axis
that does not ascend has no slope and every delay is NaN, and a channel whose size differs from the frequency axis holds
no window to slope and carries no delay.

The server computes the delay and the unwrapped phase of every complex channel of the processed frame and the `measure`
header carries them as `delay` (one array of seconds per complex channel id, the first channel with that id) and
`unwrap` (one array of degrees per channel), every number written with six significant digits; a marker readout's `delay`
and `unwrap` formats read those of its own point. An S-parameter stream processes with the default settings too, so its
frames carry `delay` before the client changes a setting; a frame layer 2 did not process carries none and the Group delay
view falls back to its own ±2-point finite difference of the frame's re/im ([web UI](webui.md#vna-views)).

### Smoothing

`smoothing` is a stream setting: a moving average over an aperture in % of the span, 0–100, 0 (the default) off — the
ZNB's trace smoothing on the complex points (the survey's "Smoothing" row). Over `count` points the average at point i
runs over the `h` points either side of it, clipped to the trace, with `h = round(smoothing / 100 · (count − 1) / 2)`;
one pass per channel computes it as a running sum that adds and drops points as the window slides, so smoothing a whole
trace is O(n). The complex points average as vectors: on a trace whose phase turns a long way across the aperture — the
S21 of a cable with a large electrical delay, say — the vectors partly cancel and the smoothed trace's magnitude comes
out lower than the unsmoothed one, which is the defined behaviour of complex smoothing, not a fault. Layer 2 applies it to every complex channel of the processed frame — after the
trace processing, before the measurement, the trace math, the markers, the limit lines, the ripple tables and the delay
arrays — so all of them read the smoothed data, and a memory stores the smoothed frame. A smoothing other than 0 keeps
layer 2 active like a marker does.

## Time domain

An S-parameter stream can be transformed into the time domain (the survey's "Time domain transform (TDR/TDT)" and
"Time gating" rows, [research/measurements.md](research/measurements.md), whose algorithm column is the spec): with
`time_domain` on, layer 2 transforms every complex channel of the processed frame and the frame's `measure` header
carries the result (`time_domain`). The transform runs after the trace processing and before the smoothing, the
measurement, the trace math, the markers, the limit lines, the ripple tables and the delay arrays, and a gate replaces
the channel's S for all of them, as the ZNB's gate does. A `time_domain` mode other than `off` keeps layer 2 active
like a marker does.

`time_domain` is a stream setting: `{"mode", "window", "kaiser_beta", "start", "stop", "points",
"velocity_factor", "dtf_threshold", "gate"}`, default off (`mode` `off`). A transform the grid refuses, and a gate the
frame refuses, compute no response and carry their reason in `time_domain.reason`; the view shows that reason as its
empty-state text ([web UI](webui.md#vna-views)), and the gate reaches the header and the provenance only once it is
validated and applied.

- **Mode.** `off`, `lowpass_impulse`, `lowpass_step` or `bandpass`.
  - **Band-pass** transforms the windowed S over the measured band: the windowed spectrum, zero-padded to the next
    power of two at least `max(4·N, points)`, inverse FFT, and the result is the magnitude of the complex impulse
    response, linear, unit `""`, with a time resolution of about 1/span. The four times N — not the two a bare inverse
    FFT needs — is what samples the impulse's main lobe eight times across, so the interpolation onto the output grid
    reads a peak that falls between two samples of the transform's grid within 0.25 % (0.022 dB); the worst measured
    over 20 sub-bin offsets was 0.206 % (0.018 dB) with the rectangular window, the other windows ≤ 0.07 %. The
    spectrum starts at the sweep's first frequency, so the impulse of a delay τ appears at t = τ (the constant phase of
    the first point does not move it).
  - **Low-pass** needs a harmonic grid, f_k = k·Δf with the sweep's start equal to the step within 1 % of the step
    (LibreVNA cannot sweep from 0, [research/measurements.md](research/measurements.md)'s gap row "Equal frequency
    steps from DC-ish for TDR low-pass"); a grid that is not harmonic is refused with `low-pass needs start equal to
    the frequency step`, never resampled silently. The DC point is extrapolated from the first two samples as the
    VNAs do, in magnitude and phase apart: the magnitude linearly, max(0, 2·|S(Δf)| − |S(2Δf)|), the phase linearly
    and then snapped to the nearest multiple of π, because the DC point is real — a complex-plane extrapolation of a
    rotating phasor ramps the step for any cable longer than about 0.7 m at 10 MHz steps. The spectrum holds the
    harmonics 1…N and their conjugate mirrors at the grid's end, zero-padded to the next power of two at least
    `max(8·N, points)`, and the result is real: `lowpass_impulse` is the impulse response and `lowpass_step` its
    cumulative sum, unit `""` — ρ for a reflection, 1 = full reflection. The eight times N oversamples the mirrored
    spectrum the way the band-pass's four do the measured one: a reflection between two bins of the transform's grid
    reads within 2 % (measured 1.7 % with the rectangular window), and the step of an open or a short holds ±ρ from
    one point past its edge to the end of the range within 5 % for every window. The step's final value *is* the
    extrapolated DC point, so it stays the reflection coefficient for any window.
- **Window.** `rect`, `hamming`, `hann` or `kaiser` (with `kaiser_beta`, default 6), applied over the measured band
  (low-pass: over 0…f_max as the right half of the symmetric window — weight 1 at DC, falling to the window's edge
  value at the band edge, so the window never dips at the first harmonic). The inverse FFT is normalised by the sum of
  the window's weights over the grid it feeds (band-pass: the N windowed bins; low-pass: the DC point once and each
  harmonic with its mirror twice), so an impulse of |S| = 1 aligned with an output sample peaks at 1 for any window; a
  rectangular window's weights are all 1, so its sum is the bin count and the result needs no further scaling. The
  gate acts on the unwindowed response, so no window distorts the S it replaces.
- **Time axis.** `start` and `stop` in s, default 0 to the alias-free range; `points` (2–10001, default 1001) the
  grid's count. The alias-free range is 1/Δf = (N − 1)/span in both modes — the inverse FFT's period — and the grid
  may start below 0, down to −1/(2Δf): the bins past the middle of the transform's grid map to negative times by the
  periodicity (t + 1/Δf), so a grid that starts below 0 shows the left half of a response at t ≈ 0 whole. A time
  outside [−1/(2Δf), 1/Δf] is refused with `time outside the alias-free range`. The result is evaluated on the grid by
  a zero-padded FFT and a quadratic interpolation through the three samples of the transform's grid around each output
  point, clamped at the grid's ends; the low-pass impulse of a causal system lies in [0, 1/(2Δf)). A reflection whose
  delay falls between two output points is read where the grid puts it — the output grid is the user's, and a `points`
  too small for the span shows a peak between two of its points as a low one.
- **Distance.** `velocity_factor` (0 < vf ≤ 1, default 1): the distance is t·vf·c/2 for a reflection (S11, S22) and
  t·vf·c for a transmission (S21, S12), c = 299792458 m/s. The header carries both distance grids and the UI chooses.
- **Gate.** `time_domain.gate`: `{"on", "start", "stop", "shape", "type"}`. The gate is a window in the time domain on
  the transformed response — on the **unwindowed** one: the unwindowed spectrum is inverse-FFTed, gated, and
  transformed back to frequency, which replaces the channel's S for every later step, so no transform window distorts
  the S the gate leaves. `shape` `rect` (hard edges), `normal` (weight 1 over the whole interval, tapering beyond each
  edge with a rescaled Kaiser half-window, β = 6, of half the interval's width) or `wide` (the same, of the interval's
  width); `type` `bandpass` keeps the interval, `notch` removes it. The gate may start below 0, down to −1/(2Δf), and
  keeps the bins past the middle of the transform's grid at their negative times, the weight being the larger of the
  positive-time and the negative-time window, so a tapered shape keeps its representative even where its taper gives a
  small non-zero positive-time weight: a gate from −1 ns to +1 ns keeps a
  reflection at t = 0 whole. A gate with stop ≤ start is refused with `the gate's stop is not above its start`, one
  outside [−1/(2Δf), 1/Δf] with `the gate is outside the time range`; a refused gate replaces no channel and reaches
  neither the header's `time_gate` nor the frame's provenance, which carry the gate only once it is applied. The
  gate's edges decide what it keeps, not the bins: a reflection whose delay falls between two samples of the
  transform's grid is kept or removed whole, its response back in frequency matching the ungated one of the reflection
  it leaves within 0.2 dB over the middle 80 % of the band for every window and shape (measured worst 0.13 dB, the
  rect shape), and a reflection 1 ns off-centre inside a 4 ns `normal` gate loses under 0.1 dB. The back transform's
  edge effects: a hard-edged (rect) gate rings in frequency (its spectrum is a sinc); the `normal` and `wide` shapes
  taper the edges to keep the back-transformed response free of that ringing, at the cost of a transition band at the
  band edges (the research's "Kaiser-like edge shape").
- **Distance to fault.** With `bandpass` on a reflection channel, the local maxima of the impulse magnitude on the
  transform's own grid at or above `dtf_threshold` (dB re full reflection, default −30) inside [max(start, 0),
  min(stop, 1/Δf − 3/span)] are listed in `time_domain.faults` per channel with their distance and level, up to ten,
  highest first, and drawn as labelled marks on the time view. The list holds real reflections only: a candidate
  within 10 resolution cells (10/span) of a stronger local maximum of the grid — in range or not, above the threshold
  or not — is that one's window sidelobe unless it stands above the
  stronger one's level by the window's peak sidelobe level — rect −13.3 dB, hamming −42.7, hann −31.5, Kaiser
  −13.3 − 5.1·β re their peaks — plus a 0.5 dB tolerance for the grid's sampling of the sidelobe; the distance is
  measured across the grid's wrap, so the negative-time sidelobes of the t ≈ 0 response — wrapped to the cells before
  1/Δf, a few ns from the peak across the wrap — stay masked by that peak even when the search starts past it, and the
  last three cells before 1/Δf are never searched at all. With the default threshold and every window, one reflection lists one fault, two reflections
  20 dB apart and 1 m apart list two, and a reflection at t ≈ 0 lists itself and none of its wrap.
  Each is refined by the parabola through the maximum and its two neighbours, so a fault between two samples of the
  transform's grid reads at the parabola's vertex: its distance within 1 cm of the true delay's distance and its level
  within 0.05 dB, where reading the higher sample alone would put it up to half a bin away and up to 0.5 dB low.

A NaN point of a channel is treated as 0 after the window and the result warns `the channel <id> holds NaN points,
treated as 0`; no NaN or Inf reaches the JSON. |S| slightly above 1 (the LibreVNA's noise) is carried as it is.

The cost: the transform's FFTs per complex channel per frame — measured on this tree by calling it on a 4501-point
channel 50 times, in the Debug build whose `-O0 -ftrivial-auto-var-init=pattern` dominates: 6.0 ms per channel for the
band-pass with a rectangular window and 6.2 ms with a Kaiser one, 10.8 ms for the low-pass (its 8·N grid is the
band-pass's twice over), and 15.2 ms for the band-pass with the gate on, whose second inverse FFT and forward FFT run
beside the display's — under the server's mutex like the rest of layer 2; a VNA's four channels multiply it, and a VNA
sweep runs at the IF bandwidth's rate, not a spectrum analyzer's.

## Memory traces

A memory is a slot that holds a copy of one processed trace: the frame layer 2 processed for the client — after
averaging or hold, before the trace math — with its provenance, time, the layer-2 trace mode it was processed under and
the number of the [trace](#traces) it was stored from.
The slots are **MEM1–MEM4**, four per client and trace stream. The count follows the front panels of the
[survey](analyzer_features.md): the R&S FSH keeps one memory trace per live trace (two traces, two memories, both white
— Operating Manual §3.2.5.4), and the survey's largest trace count is four (Siglent, Rigol and FieldFox), so four slots
cover every instrument in the survey; MEM1 serves the FSH's one-memory use as the memory of the live trace — no slot is
special in the design. The names are MEM1–MEM4, not M1–M4: the marker
names `M1`, `M2`, … belong to the markers ([Markers](#markers)), and one namespace per kind keeps the marker table and
the provenance line unambiguous. The slots belong to the client, like the rest of the layer-2 state: two tabs are two
users at two screens, so one tab's store, clear or math never changes what the other sees. The slots are the client's
state per (device, stream) and survive a `measure.set` that ends the processing (all traces `clear_write` or `blank`,
without markers and no math); they are dropped when the client unwatches the device or disconnects, and a new watch starts with none — the
client sends its settings again after it. Persistence across sessions is the file below, not the slot: the file survives
a reload and a server restart, the slot does not — after a reload the user loads the file again.

- **Store.** `measure.store` replaces the slot's previous content with the last frame layer 2 processed for the client
  on that stream — the [processed frame](#traces) after averaging or hold, before the trace math, or the device's frame
  when layer 2 processed none, recorded under `clear_write` — and answers with the slot's file; with no frame yet it is
  refused with `no frame yet`. The request names the [trace](#traces) it stores from (`trace`, 1–6, default 1): the slot
  records that trace's mode and number; a `trace` outside 1–6 is refused with `trace is not within 1-6` and a blank
  trace with `trace N is blank`, both before the `no frame yet` check. Storing into
  the slot the math names is allowed: the memory holds the trace before the math, so the math keeps comparing against
  it.
- **Clear.** `measure.clear` empties the slot.
- **Shown.** Which slots are drawn beside the live trace is the browser's choice per session (the Traces tab's Show
  checkboxes); a stored slot's file travels with the answer of its store or load, so a view draws what the session
  shows without asking the server again.
- **Save and load.** A slot is saved to a file and loaded back. The file is one binary frame message — the protocol's
  frame encoding ([protocol.md#binary-frames](protocol.md#binary-frames)) of the stored frame, with the `measure`
  header carrying the slot's trace mode, the trace number it was stored from and the server's group delay of the frame
  (`{"trace_mode": "max_hold", "trace": 2, "delay": {"s11": […]}}`; a file without the header loads as clear/write,
  trace 1, no delay), so the file is a pure function of the stored frame, mode, trace number and delay and the save →
  load round trip is byte-exact. It is lossless for
  the slot — the trace as delivered (float32, the x axis, the channels, the provenance and the times in the header),
  the layer-2 trace mode, the trace number and the server's group delay — so a memory survives a reload and a server
  restart through the file. `measure.save` answers with the slot's file (base64);
  `measure.load` parses the file — the mode, the trace number and the delay from the header JSON, an absent `trace`
  reading as 1 and an absent `delay` as none, the frame with the
  frame decoder — stores them
  into the slot, and answers with the stored frame's file. A file whose `delay` is not an object of arrays is refused
  with `the file's delay is not an object of arrays`. A file that is not a frame message, whose `stream` is not the
  stream named in the request, whose channels do not match the stream's — an id that is no channel of the stream, or a
  unit or complex-or-not that differs from the device's last frame on that stream for that id when it has one — or one
  whose frame is 2-D (carries a `y` axis), is refused with the reason; the device id in the file is ignored — a file
  names a stream, not a session. The loader refuses a `trace_mode` that is not one of the five non-blank mode names of
  [Traces](#traces) — `clear_write`, `average`, `max_hold`, `min_hold`, `view`; a file cannot carry `blank`, no store
  makes one — with `the file's trace_mode is not a trace mode`, and a `trace` that is not within 1–6 or no integer with
  `the file's trace is not within 1-6`. `measure.save` on a slot that holds no trace is refused with
  `memory MEM1 holds no trace` (the slot's name in place of MEM1).

## Trace math

The trace math replaces a trace's displayed channel with the difference, the power sum or the ratio to another trace
or to a memory, as the R&S trace mathematics do (`CALCulate:MATH` "relating traces to trace 1", K40 §7.2.5; the front
panel subtracts the memory trace from the live trace and vice versa, Operating Manual §3.2.5.5). Two settings carry
it:

- a trace's own `math` (doc/protocol.md#layer-2): `T<n>` — `Ta − Tb` against trace n's delivered channel, `+T<n>` —
  `Ta + Tb` in power against it, or `MEM1`–`MEM4` — `Ta − MEMn` against the slot. The math runs after the trace's own
  processing, on real channels only; a complex channel carries the reason `the trace math does not apply to a complex
  channel` in the entry's `math_reason`. A trace target that is blank or whose source left the stream carries
  `trace N delivers no channel`; a trace target in another unit than the trace's (a `view` frozen before an antenna
  factor was applied) carries `the units of the two traces differ`; a memory target follows the rules below.
- the stream's `memory_math`: the slot (MEM1–MEM4) or none, on the whole displayed live trace. It runs after the
  per-trace math; the operation follows the channel:

- **A real channel** (a dB, `W` or `V` unit): the result is the difference of the two levels on the dB scale —
  `to_db(data) − to_db(memory)` — in `dB`: for a dB unit the plain difference of the values, for `W` 10·log10 of the
  power ratio, for `V` 20·log10 of the voltage ratio. This is the normalisation of a real trace (data − memory).
- **A complex channel** (an S-parameter): the result is `data / memory`, complex, in no unit (`""`, as an S-parameter
  channel): the uncalibrated thru normalisation, what the VNA's memory division gives. A memory point of zero gives an
  infinite or NaN value, carried as it is in the frame's float32 data.
- **A plain unit**: the plain difference of the values, in the channel's unit (the marker Delta rule of
  [Markers](#markers)).
- **A power sum** (a trace's `+T<n>` math): the two values are added as powers and the result is a level in the
  channel's unit: −10 dBm + −10 dBm is −6.99 dBm, 1 W + 2 W is 3 W, 3 V + 4 V is 5 V. A plain unit gives the plain sum.

The result frame keeps the live frame's x axis and provenance — the math is a display transform, not a new
measurement; the memory's own provenance and time travel with the memory trace. The result frame's channels carry the
unit `dB` (a difference of real channels with a dB, `W` or `V` scale), `""` (a complex channel) or the channel's own
unit (a power sum, a plain unit), and a marker readout's `unit` follows the trace it was evaluated on — the result frame for a marker on the live
trace, the memory's channel for one on a memory — so the marker table and the plot's axis show the difference. Markers
evaluate on the result like on any processed trace.

**The x axis and the channels must match.** The math needs the memory's x axis to equal the frame's — the same unit,
the same form (grid or points), the same count, and for a grid the same start and stop, for points the same values —
and its channels to equal the frame's: the ids in order, the units and complex-or-not, the [restart
rule](#trace-processing)'s axis and channel checks. The memory holds the [processed frame](#traces) — one channel per
non-blank trace plus the unsourced raw ones — so the match holds while the stream's traces stand as they were at the
store. The comparisons are exact (the same doubles), as both frames come
from the same device settings. When either does not match, the math is not applied to that frame and the header's
`memory_math` carries the reason — `the memory's x axis does not match the frame's` or `the memory's channels do not
match the frame's`; there is no interpolation guess. The FSH manuals state no interpolation for the trace math: the
memory trace is a bitmap and modifications to measurement settings like span or reference level are not reflected in it
(Operating Manual §3.2.5.4), so a mismatched memory is a refusal, not a resample. A slot that holds no trace carries the
reason `memory MEM1 holds no trace` (the slot's name in place of MEM1).

**A reference taken with a generator's output on** holds only for the settings it was taken with: it is the response of
the setup, which the settings shape. When the memory's provenance has `generator.output` true and a setting that both the
memory and the frame carry differs — the output switched off included — the math is not applied and the reason is
`the settings changed since the reference was stored with the output on`. A tracking generator's normalisation is this
memory math: store the trace with a through connected, then show the live trace minus the memory.

### Markers on a memory

A marker may sit on a memory trace: its `trace` field names the slot (`""` — the default — is the live trace). The
server evaluates it on the memory's channels, with the memory's provenance and the layer-2 trace mode the memory was
delivered under — the [noise rules](#noise-marker) (held trace, the average correction) apply under that mode — and the
readout says which trace it is on. A marker on a slot that holds no trace is not found, with the warning
`memory MEM1 holds no trace` (the slot's name in place of MEM1). `of` names markers on the same trace only: a marker
whose `of` lies on another trace or another channel is not found; one whose `reference` does is found,
without `dx` and `dy` (the last rule of [Markers](#markers)).

## Measurements

A measurement is a function from the frames and its parameters to a result and warnings; it never changes device
settings ([Rules that are fixed](#rules-that-are-fixed)). Layer 2 computes eleven — the analyzers' spectrum
measurements, the zero-span measurements and the cable loss of the [survey](research/measurements.md), whose algorithm
column is the spec — each one an `id` with its settings and result fields ([protocol](protocol.md#layer-2)):
`channel_power` (channel power and its density), `aclr` (the adjacent channel leakage ratio), `obw` (the occupied
bandwidth, in x % power or x dB down), `cnr` (C/N and C/N0), `harmonics` (the harmonics and THD), `toi` (the
third-order intercept from two tones), `peak_table` (the N highest peaks), `burst` (the burst power and power versus
time), `gate` (the mean, peak and minimum power inside a time gate), `am` (the AM modulation depth) and `cable_loss`
(the one-way loss of a cable from its return loss).

**The frame and the channel a measurement reads.** Every measurement reads the processed frame's first channel — the
delivered channel of the lowest-numbered non-blank trace — before the trace math, and it needs a channel in a power
unit: a dB, `W` or `V` scale ([Units](#trace-processing)). A complex channel carries the warning `not a real channel`,
a plain one `not a power unit`, a stream without a channel `the stream has no channel`, one that holds no point
`the channel holds no points`. Every measurement but `cable_loss` needs the RBW of the
provenance (`spectrum.rbw`) too; without one it carries `no RBW in the provenance` and no result — a reason, never a
wrong number. The result travels in the frame's `measure` header as `measurement` (doc/protocol.md#layer-2) and the web
UI shows it in its Measure chip and the readout corner.

**The zero-span measurements.** `burst`, `gate` and `am` read a zero-span frame — the frame's `x` is in `s`, the level
at the center frequency against time ([device model](device_model.md) §6 "Zero span"); any other frame carries
`not a zero span` and no result, and every other measurement of a zero-span frame carries `not a spectrum` and no result. Their envelope is the level filtered by the RBW and read by the channel's detector, so
a rise or fall faster than about 1/RBW is not resolved; a burst result whose measured rise or fall is faster than about
1/RBW carries the caveat `the envelope is the level filtered by the RBW and read by the channel's detector; rise and
fall faster than about 1/RBW are not resolved` as its last warning, after any reason.

**The noise density.** Where a result carries a noise density it follows the noise density rule
([Rules that are fixed](#rules-that-are-fixed), [Noise marker](#noise-marker)): N = P̄ − 10·log10(RBW · ENBW ratio) + C,
with P̄ the level of the band read — the [Noise marker](#noise-marker) reads one point, the CNR's noise band the power
average of the band's points — and C the rule's correction from the detector, the device's trace mode and averaging
and, for a layer-2 mode, the mode of the trace whose channel the measurement reads. A held trace carries `held trace`,
a detector outside `sample` and `rms` the warning naming it, and a device average the warning naming the missing
averaging domain, each with no density; without an ENBW ratio the density uses 1
with the warning `no ENBW ratio, using 1`.

- **Channel power** (`channel_power`): the power summed over the points whose x lies between `start` and `stop` (the
  frame's x unit), converted back through the channel's scale — `10·log10(Σp)` for a dB, `W` or `V` unit. `value` is
  that power in the channel's unit; `density` is it per Hz — the level's dB scale minus `10·log10(stop − start)`, in
  the unit per Hz (`dBm/Hz` as the browser shows it) — and a window of no width carries no density. A window that holds
  no point carries no result with `no points in the window`.

- **ACLR** (`aclr`): the main channel is `start`…`stop`; `adjacent` lists up to 4 adjacent-channel pairs, each an
  `offset` — the distance in the frame's x unit from the main channel's centre `(start + stop) / 2` to the adjacent
  channel's centre — and a `bandwidth` above 0. The upper adjacent channel spans `centre + offset ± bandwidth / 2`, the lower one mirrors
  it. A band's power is the channel power of its points and its ratio is that power minus the main channel's power, in
  dBc. `value` is the main channel's power in the channel's unit; every adjacent entry carries its `offset`,
  `bandwidth` and the `lower_power`, `lower_ratio`, `upper_power` and `upper_ratio` of its sides. A side whose window
  holds no point carries no power or ratio, and the warning `the adjacent channel at offset <offset> holds no points`
  (the offset in the frame's x unit) names it. A main window that holds no point carries no result with `no points in the window`. At
  least one adjacent channel is needed; a settings without one is refused
  (`measurement: aclr needs an adjacent channel`).

- **OBW** (`obw`): the occupied bandwidth over the whole frame. In `percent` mode (the default; `percent` within
  0–100, default 99) the power is summed from the low end and from the high end of the span until each holds
  `(100 − percent) / 200` of the total; the edges are the x of the points where each running sum reaches that share,
  the bandwidth `upper − lower`. In `db_down` mode (`db_down` above 0, default 3) the edges are where the level falls
  `db_down` dB below the highest point, each searched outward from it and interpolated linearly between the last point
  above and the first at or below — the N dB down rule of the [markers](#markers); a side that never falls that far
  carries no result with the warning naming it (`the level does not fall 3 dB on the lower side`). The result carries
  the bandwidth as `value` in the frame's x unit and the `lower` and `upper` edges, the `centre` and its `offset` from
  the span's centre `(x_min + x_max) / 2`, all in the frame's x unit.

- **CNR** (`cnr`): the carrier channel is `start`…`stop`; its power is `C`, the channel power of its points. The noise
  band is centred at `(start + stop) / 2 + noise_offset` and `noise_bandwidth` wide, both in the frame's x unit (above
  0; a band overlapping the carrier is refused, `measurement: the noise band overlaps the carrier`); its power-average level is P̄ and its
  density N0 follows the noise density rule above. `value` is C/N = `C − N0 − 10·log10(stop −
  start)` in dB — the carrier power against the noise power in the carrier's bandwidth — and `cn0` is C/N0 = `C − N0`
  in dB; `carrier` (C), `noise` (the band's power in the channel's unit) and `density` (N0, in the channel's unit per
  Hz) travel with them. A carrier window that holds no point carries `no points in the window`; a noise band that holds
  no point `the noise band holds no points`; a carrier window of no width carries no C/N and no `cn0` with `the carrier
  window holds no bandwidth`.

- **Harmonics and THD** (`harmonics`): the fundamental is `fundamental` (Hz) when given, else the highest point of the
  channel; its x is `fundamental_x` and its level `value` in the channel's unit — a given fundamental's level is read
  as the highest point within ±`window` of it. A given fundamental outside the frame's x range carries `the fundamental
  is outside span`, no `value`, and no harmonic is searched. The `count` harmonics (2–10, default 5) are searched at
  `n · fundamental` for n = 2…count as the highest point within ±`window` of it (the frame's x unit; a window that
  holds no point reads the point nearest the expected frequency, and `window` 0 always does); a harmonic whose expected
  frequency lies outside the frame's x range is reported as `outside span` with no level, never guessed. Every searched
  harmonic carries its `n`, the `x` of the point its level was read at and its `level` in dBc against the fundamental.
  THD is the ratio of the harmonic powers' square root sum to the fundamental power, `sqrt(Σ 10^(L/10))` with L the
  levels in dBc; `thd_percent` is 100·THD and `thd_db` is 20·log10(THD); with no harmonic in the span both are absent
  and the warning `no harmonics in the span` names it.

- **TOI** (`toi`): the two tones are `tone1` and `tone2` (Hz) when given, else the two highest peaks of the channel —
  the local maxima of the [markers](#markers) ordered by level, the two highest, each at the middle of its run and
  keeping its peak's level. A given tone's level and an IM3 product are read as the highest point within ±`window` of
  their frequency — a window that holds no point reads the point nearest the frequency, and `window` 0 always does —
  and each tone carries the `x` its level was read at. A tone outside the frame's x range carries `the tone at <x> is
  outside span` and no result, and a channel with fewer than two peaks `fewer than two peaks`. The third-order products
  are the lower `2·f_low − f_high` and the upper `2·f_high − f_low`, with f_low < f_high; a product whose expected
  frequency lies outside the frame's x range is reported as `outside span` with no level. Per side the TOI is
  `P_tone + (P_tone − P_IM3) / 2` in the channel's unit, with the tone on that side's frequency — the lower side from
  f_low, the upper one from f_high; `value` is the mean of the sides in the span. Both products outside the span carry
  no `value` with `both IM3 products are outside span`.

- **Peak table** (`peak_table`): the local maxima of the channel that stand out by the stream's peak excursion
  ([markers](#markers)'s excursion rule), at or above `threshold` in the channel's unit (absent: no threshold),
  ordered by level and then x; the first `peaks` of them (1–100, default 10). `value` is the highest peak's level in
  the channel's unit; `peaks` lists one `{"x", "y"}` per peak, the run's middle x and its level. With no peak left the
  result carries no `value` and the warning `no peaks above the threshold`.

The three zero-span measurements follow the survey's rows "Power versus time, burst (zero span)", "Gate" and "AM
modulation depth" ([research/measurements.md](research/measurements.md)); their algorithm column is the spec.

- **Burst / power versus time** (`burst`): the on/off threshold is `db` dB below the peak (default 3) or, when
  `threshold` is given, the absolute level in the channel's unit; a point enters an on-period at or above the threshold
  and leaves it only below threshold minus 1 dB, so ripple near the threshold does not split one burst. Burst power
  is the mean of the linear power over all on-periods — averaged in linear power, not in dB — and is `value` in the
  channel's unit; the mean burst power must stand at least `db` above the off level, else the window carries the reason
  `no burst above the threshold` and no number, never bursts of noise. `off_level` is the mean of the linear power
  over the off-points outside the rise and fall ramps of the first burst — the points between its 10 % and 90 %
  crossings are ramp, not off level. A burst touching the window's edge is cut and its width and its place in the
  train are not observable, so `rise_time`, `fall_time`, `width` and the period read from the complete bursts:
  `width` spans the first complete burst's threshold crossings, interpolated at both edges; `rise_time` and
  `fall_time` are the times between its 10 % and 90 % points of the linear power step from the off level — the raw
  mean over the off-points, before the ramps are excluded, since the exclusion needs these very crossings — to the
  burst's mean on-level power, the rise's 10 % point searched within the gap before the burst and the fall searched
  from the burst's end onward, so ripple on the top is not taken as the fall; a burst whose rise or fall holds no
  point for its crossings carries `the first burst's rise is not inside the window` or
  `the first burst's fall is not inside the window`. `period` is the mean distance between the first on points of
  consecutive complete bursts, `frequency` is 1/`period` in Hz and `duty_cycle` is 100·`width`/`period` in % — the
  three need at least two complete bursts and carry the warning `needs two bursts` with no value when fewer are there,
  never a guess. A window whose bursts all touch an edge carries no `width` and the warning
  `the bursts touch the window's edge`. `on_periods` lists one `{"start", "end"}` per on-period in s, and
  `rise_points` and `fall_points` carry the first burst's 10 % and 90 % points as `{"x", "level"}` for the plot. A
  window with no burst above the threshold, or with every point on, carries no `value` and the warning
  `no burst above the threshold`.
- **Time gate** (`gate`): `gate_start` and `gate_stop` in s select the gate; a missing one reads as the whole window.
  `value` is the mean of the linear power over the gate's points — averaged in linear power — in the channel's unit;
  `peak` and `min` are the highest and the lowest level inside the gate in the channel's unit. A gate that holds no
  point carries no result and the warning `no points in the gate`.
- **AM modulation depth** (`am`): m = (Vmax − Vmin) / (Vmax + Vmin) of the voltage envelope, the level converted from
  the power unit to linear voltage first; `value` is 100·m in %. `frequency` is the modulation frequency in Hz, 1 over
  the period of the envelope's rising crossings of the mid level (Vmax + Vmin) / 2, interpolated between the points; a
  crossing counts only after the envelope went below the mid level minus a tenth of its span, so noise and flat tops
  do not multiply the crossings. The crossings are read as they are: on a window of noise alone the crossings belong
  to the noise and the frequency is not a modulation frequency, while the depth still reads the envelope's extremes.
  An envelope with fewer than two crossings carries no `frequency` and the warning `the envelope holds no two peaks`.
  `vmax` and `vmin` are the envelope's highest and lowest level in the channel's unit; an envelope of no level
  (Vmax + Vmin = 0) carries no `value` and the warning `the envelope is zero`.
- **Cable loss** (`cable_loss`): the one-way loss of a cable ended in a short or open, read from its reflection S11
  (or S22) — the survey's "Cable loss" row. The return loss RL = −20·log10|S11| dB, and a round trip loses twice the
  cable loss, so the one-way loss is loss(f) = −10·log10|S11| dB, half the return loss. It reads the frame's first
  channel like every measurement but needs a **complex** reflection channel — S11 or S22 — so it runs before the
  real-channel and power-unit guards; any other channel carries `not a reflection`. A window of `start` and `stop`
  both 0 reads as the whole span; a window outside the span carries `the window is outside the span`, and one that
  lies partly outside it is clipped to the span — only the points inside the window carry a loss. `value` is the
  mean loss over the window in dB, `start_loss` and `stop_loss` the loss at the window's first and last points, and
  `per_metre` the mean loss per metre when `length` (above 0) is given. A zero or non-finite point carries no loss; a
  window holding none carries `no points in the window`.

## Limit lines

A limit line is a rule evaluated on every used frame beside the markers, with a pass/fail verdict, a margin and the x
ranges where the trace fails it — the analyzers' limit lines and limit test (the FSH's `CALC:LIM<k>` lines with their
limit-check message, Operating Manual §3.2.8; the survey's rows "Limit lines", "Relative
limit lines" and "Limit lines on S-parameters", [research/measurements.md](research/measurements.md)). Up to **8 lines
per stream**; a request with more is refused. Each line has:

- an **id** — a non-empty string, unique in the list — and a **name** for the display;
- a **kind**: `upper` (fails where the level is above the line) or `lower` (fails where it is below);
- **points**: at least 2 `(x, y)` pairs, the x ascending (two equal x make a vertical step) and all finite; the line covers the x range from its
  first to its last point;
- an **interpolation** in x: `lin` (the level between two points is linear in x) or `log` (linear in log x, which needs
  every x above 0);
- a **unit** for the y values: the unit an absolute line is compared in, `dB` for a relative one;
- a **format** — `logmag` (the default), `phase`, `unwrap`, `delay`, `swr`, `mag`, `re` or `im`, the
  [VNA formats](#vna-formats)' names: what an absolute line on a complex channel is evaluated in
  ([Units and formats](#limit-lines));
- its **target**: a channel of the stream (`channel`), or a layer-2 trace (`trace_no`, 1–6, default 1) — the delivered
  channel of that trace, or, when the trace delivers none, the first delivered channel with its source id, as a marker's
  does ([Markers](#markers));
- for a **relative line** a **reference**: the **reference level** (`ref_level`) or a **marker** (its id).

**The comparison.** The line is interpolated at every trace point whose x lies inside the line's x range — no
extrapolation; a point outside is not evaluated. The margin is `line − level` (upper) or `level − line` (lower), and the
line fails where the margin is negative. A non-finite level takes no part, the exception being `swr` at |Γ| ≥ 1 whose
+∞ takes part and fails the upper line ([Units and formats](#limit-lines)). Per line the result carries: pass/fail, the
worst — smallest — margin and its x, and the failing x ranges: the runs of consecutive failing points merged into
`[start, end]` pairs, capped at 32 ranges. The overall verdict fails when an evaluated line fails and passes when every
line is evaluated and passes; otherwise the report carries no verdict. A line that is
skipped — its unit or reference it does not hold, its trace delivering no channel, or its x range holding no trace
point — carries a reason and no verdict.

**Units and formats.** An absolute line on a real channel is compared only when its unit equals the target channel's
unit; a trace in another unit skips the line with a reason, never comparing silently. A line on a complex channel (an
S-parameter) names its **format** — `logmag` (the default: the line compares at the magnitude in dB,
`10·log10(re² + im²)` = 20·log10|S|), `phase` (°, wrapped), `unwrap` (°, the channel's unwrapped phase,
[Group delay](#group-delay)), `delay` (s, the stream's group delay,
[Group delay](#group-delay)), `swr`, `mag`, `re` or `im` — and is evaluated in that format: the point's value in the
format against the line's y values in the format's unit (dB, °, s or none); a line whose `unit` is no the format's unit
skips with the reason `the line's unit is not the format's unit`. A line whose format is no `logmag` on a real channel
skips with the reason `the format needs a complex channel`. A relative line ignores its format field and compares in
log mag dB. A `swr` point at |Γ| ≥ 1 is +∞ — a level that takes part: it fails every upper limit line and every ripple
max and passes the lower ones. A point
whose format value is any other non-finite number — a `delay` point with no frequency step, an `unwrap` point whose
complex value is non-finite — takes no part.

**Relative lines.** The y values of a relative line are offsets in `dB` from its reference. To the reference level the
line is `ref_level + y` at every x, the reference level read from the frame's provenance through the `spectrum.ref_level`
tag; a provenance without it skips the line with a reason. To a marker the points are offsets from the marker's point:
`x + marker_x` and `y + marker_y`, so the line shifts with the marker — its x and y move as the marker tracks. The
marker's level is read from the frame's marker readout (the magnitude in dB on a complex channel); a reference marker
that is not found, or that sits on another channel than the line's target, skips the line with a reason. A relative
line on a channel in a linear unit — any unit that is no dB scale and no complex channel's magnitude — is skipped with
a reason too, never comparing dB offsets against linear levels.

**Stop on fail.** A stream option (`stop_on_fail`): when a frame's verdict fails, the server stops the device's
continuous run — it writes `false` to the parameter tagged `spectrum.continuous` through the device's runner, the write
the Stop button sends — when the schema carries it, it is writable and its value is true; otherwise the fail is only
reported. This is layer 2's one action that changes a device setting, and it happens whoever holds control, like the
rest of layer 2; the UI says why from the failing frame's `limits` results.

The results travel in the frame's `measure` header as `limits` (doc/protocol.md#layer-2) and the web UI shows them: the
lines drawn on the plot, the `PASS`/`FAIL` badge, the worst margin in the readout corner and the Limit lines section of
the Measure chip (doc/webui.md#layer-2).

## Ripple limits

A ripple table is a band table per trace, the ZNB's Ripple Test (the survey's "Ripple limits" row,
[research/measurements.md](research/measurements.md)). A stream holds up to **8 tables**; each has:

- an **id** — a non-empty string, unique in the list (`R1`, `R2`, … when a file gives none) — and a **name** for the
  display;
- a **trace_no** (1–6, default 1): the layer-2 trace the bands read, its delivered channel as a limit line's does;
- a **format** — the [VNA formats](#vna-formats)' names, `logmag` the default — what the bands measure;
- **bands**: 1–64 `{f1, f2, max}` rows, `f1 < f2` and all finite, the band's edges in the frame's x unit and its limit
  in the format's unit. A band outside the device's last frame's span is refused at `measure.set` when that frame is
  known.

**The verdict.** Per band the measured ripple is the peak-to-peak — the largest minus the smallest — of the format
values of the points whose x lies inside `[f1, f2]`, inclusive; a non-finite value takes no part, the exception being
`swr` at |Γ| ≥ 1 whose +∞ measures an infinite ripple and so fails the band against any finite max. A band passes when the
measured ripple is at or below `max`; a band with no point carries the reason `the band holds no points` and no verdict.
A table whose trace delivers no channel carries `the table's trace delivers no channel`, and a table none of whose
bands holds a point carries `no band holds a point`; both carry no verdict.
A table is evaluated when at least one of its bands is, and passes when all its evaluated bands pass; the report fails
when an evaluated table fails, passes when every table is evaluated and passes, and otherwise carries no verdict. On a real channel a table measures the channel's values in the channel's unit, and a
table whose format is no `logmag` there skips with `the format needs a complex channel`, as a limit line does.

The results travel in the frame's `measure` header as `ripple` (doc/protocol.md#layer-2); the web UI shows them in the
plot's `PASS`/`FAIL` badge beside the limit lines' verdict and as the bands' brackets on the views whose format matches
the table's (doc/webui.md#vna-views) — a table whose format no view shows still gives its verdict.
`measure.ripple.import` and `measure.ripple.export` carry the tables as JSON and CSV files next to the limit lines'
([protocol](protocol.md#ripple-files)); a ripple verdict does not stop the device's run — `stop_on_fail` is the limit
lines'.

## Input warning

The server warns when a frame's level nears or passes the device's maximum safe input, and the frame's header carries
`input_warning` (doc/protocol.md#binary-frames); the web UI shows its badge (webui.md). A plugin whose device has a
damage level documented in the repository carries the read-only parameter `max_input_level` tagged
`device.max_input_level` (dBm, device model §5); a device without one carries no parameter and no frame of it is ever
warned.

**What is compared.** Per frame, the server takes the highest level of the device's **raw** frame — the maximum of the
values of its real channels, as the device reports them, before any layer-2 processing; RFBench applies no level offset
or transducer factor of its own, so the device's own corrections travel in the values it reports — and compares it with
the `max_input_level` value. Only channels whose unit is `dBm` take part: a channel in any other unit is skipped, not
converted, because its reference is not the device's input level; a frame with no `dBm` real channel is never warned.
The warning is `over` at or above the maximum and `near` within 10 dB below it, and the header then carries
`{"state", "level", "max"}` with the frame's level and the device's maximum in dBm. A signal outside the sweep window
is not seen: the comparison reads the frame's points only.

## Calibration

VNA error correction from the standards of an electronic calibration box (LibreCAL) or of a mechanical kit. The library
holds the math only (`measure/src/calibration.cpp`, `rfbench/measure/calibration.hpp`): it takes raw sweeps and the
standards' coefficients and does no I/O. The server drives the devices and corrects the frames ([protocol](protocol.md#calibration)).

**Coefficients.** A standard is a table of its actual S-parameters over an ascending frequency grid: one value per
frequency for a reflection, S11, S21, S12, S22 for a through, whose port 1 is the lower of its two box ports. Between two
table frequencies the real and imaginary parts are interpolated linearly; a table says nothing outside its range.

### Kits

`measure/src/kit.cpp` (`rfbench/measure/kit.hpp`) gives a mechanical standard's coefficients at the sweep's frequencies,
referred to Zr = 50 Ω; a standard with a measured table uses the table instead. The model is the offset line with a
terminating polynomial of the kit data sheets (Agilent AN 1287-11). With offset delay τ, offset loss δ (Ω/s at 1 GHz),
offset impedance Z0, ω = 2πf and k = √(f / 1 GHz):

- line: γl = α + j·(ωτ + α) with α = δτk / (2·Z0), and Zc = Z0 + (1 − j)·δk / (2ω);
- open: C(f) = C0 + C1·f + C2·f² + C3·f³, Γt = (1 − jωC·Zc) / (1 + jωC·Zc);
- short: L(f) = L0 + L1·f + L2·f² + L3·f³, Γt = (jωL − Zc) / (jωL + Zc);
- load: Γt = (R + jωL0 − Zc) / (R + jωL0 + Zc);
- reflection: Γ = (ρ + Γt·e^(−2γl)) / (1 + ρ·Γt·e^(−2γl)) with ρ = (Zc − Zr) / (Zc + Zr);
- through: with t = e^(−γl), S11 = S22 = ρ·(1 − t²) / (1 − ρ²t²) and S21 = S12 = (1 − ρ²)·t / (1 − ρ²t²).

The ideal kit is every delay, loss and coefficient 0, Z0 = R = 50 Ω.

**Error terms.** One port gives SOL, two to four ports give SOLT, without isolation. They are solved at every
calibration sweep point that lies inside the range of all standards used.

- One port (3 terms: directivity D, source match S, reflection tracking R): the model is Γm = D + R·Γa / (1 − S·Γa), so
  each standard of actual value Γa and raw value Γm gives D + Γa·Γm·S − Γa·Δ = Γm with Δ = D·S − R.
- Per driven port i and receiving port j, from the through T (port 1 on the driven side, δ = T11·T22 − T21·T12, raw
  M11 = S_ii, M21 = S_ji, X = M11 − D): load match L = (X·(1 − S·T11) − T11·R) / (X·(T22 − S·δ) − δ·R), transmission
  tracking Tr = M21·(1 − S·T11 − L·T22 + S·L·δ) / T21. A through between box ports in the reverse order of the VNA ports
  is turned around.

A singular system (two equal standards, nothing connected, no transmission through the through) gives no calibration;
the error names the port or port pair and the frequency.

**Correction.** For each driven port i: b_ii = (M_ii − D_i) / R_i, a_ii = 1 + S_i·b_ii, and for j ≠ i b_ji = M_ji / Tr_ij,
a_ji = L_ij·b_ji; the corrected matrix is B·A⁻¹. Every parameter of the calibrated ports is required: a frame without one
(a two-port calibration on a forward-only sweep) is left unchanged. Channels of other ports are left alone.

**Frequencies.** At a sweep point between two calibration points, each error term's magnitude and phase (the short way
round) are interpolated linearly. A point outside the calibrated span is not corrected: it stays raw, as does a point
whose matrix A is singular, and the frame stays `uncalibrated`. The flag is cleared when every point of the calibrated
parameters is corrected and the frame holds no other, raw S-parameter (s21 beside a one-port calibration's s11). A frame whose x is not a frequency (power sweep, zero span) is corrected at a frequency the
caller gives. The server gives the stimulus frequency for a power sweep, whatever its axis (equal end levels make it zero
span), and the start frequency for any other zero span.

**Port detection.** As the LibreVNA GUI does it: N + 1 measurements of the raw S_pp, first with all N box ports open,
then with box port k shorted and the others open. For each VNA port, d_k = |S_pp(k) − S_pp(open)|; the port is on the box
port with the largest d_k if that is strictly greater than 0.25 (on a tie the lowest k), otherwise it is unused, as is a
port not excited in every measurement. An assignment, detected or chosen by hand, is refused when two VNA ports share a
box port or no port is assigned.

**Cost.** The terms are interpolated once per frame grid and cached; every further frame on that grid costs one N × N
solve per point. For 10001 points and four S-parameters on one desktop core (Release): about 14 ms for the first frame of
a grid, 1.7 ms for the following ones.

## Markers

A marker is a rule evaluated on every used frame, on the result of one [trace](#traces) (default: trace 1) or of one
channel of the stream. Markers are listed in order, and a marker refers only to markers before it.

**The peak chain.** On one trace (its `trace_no`, or its memory slot), the markers that track and are of the peak
family — `peak` and `next_peak` — form a chain in list order: the first stays as it is, and each further one becomes a
`next_peak` of the marker before it in the chain, so two tracking peak markers never sit on the same peak (the FSH's
"New Marker" at the next maximum, Operating Manual §5.2.6.3). The chain runs on the server on every `measure.set`
(doc/protocol.md) and never touches a marker's `reference`; a marker switched off (`enabled` false) leaves the chain —
it carries no readout and is not drawn, but a marker that places relative to it (`of` or `reference`) still resolves it
on the frame.

| Kind | Placed at |
| --- | --- |
| `x` | the point nearest to `x` (the frame's x unit); not found, with the warning `out of window`, when `x` lies outside the x range |
| `peak` | the highest point; on a plateau (equal neighbouring points) the middle of the first highest run |
| `min` | the lowest point; on a plateau the middle of the first lowest run; refined by the parabola like `peak` |
| `next_peak` | the next peak below the marker `of`: the local maxima (runs of equal points whose neighbours, or the trace edge, are lower) ordered by level, then x; the first that stands out by the peak excursion after the run that holds `of`, or, when `of` is not a peak, below its level; not found when none is left |
| `peak_left` | the next peak to the left of the marker `of`: the local maximum nearest to the left of `of`'s x that stands out by the peak excursion; not found when none is left |
| `peak_right` | the next peak to the right of the marker `of`, as `peak_left` to the right |
| `ndb` | the two points where the level falls `db` (> 0) below the marker `of`, searched outward from it, each interpolated linearly between the last point above and the first at or below; not found when either side never falls that far |
| `noise` | the point nearest to `x`, fixed like `x` (a placed marker, it never searches); its readout is the noise power density at that point (Noise density below) |

- **Peak excursion.** A local maximum stands out by the excursion E (dB, ≥ 0, default 6) when, on each side, the level
  falls to E below it or lower before it rises above the maximum's level or the trace ends; a side without points (the
  maximum at the trace edge) does not count. This is the analyzers' peak excursion (the drop to the lowest point between
  the peak and the next higher one); `peak` ignores it, and E = 0 counts every local maximum.
- **Track.** A `peak`, `min`, `next_peak`, `peak_left` or `peak_right` marker tracks by default: its search runs on
  every frame. One that does not track is searched on the first frame where it is found and from then on is an `x` marker
  at the x it found; the search runs again when `measure.set` changes the marker, and after a new watch. A marker the
  user places on the plot (click or drag) or adds as a `noise` marker is fixed at its x and never searches.
- **Interpolation.** `peak`, `min`, `next_peak`, `peak_left` and `peak_right` are refined by the parabola through the dB
  values of the point and its two neighbours; a point at the trace edge or on a plateau keeps its own x and level. `x`
  and `noise` read the point's value.
- **Delta.** A marker with `reference` also reports `dx` = x − x_ref and `dy` = level − level_ref in dB (for a unit
  outside the dB, `W` and `V` rows above: the plain difference).
- **Levels and dB.** Searches compare dB values: the unit's level for a dB unit, 10·log10 for `W`, 20·log10 for `V`, the
  value for any other unit, and 10·log10(re² + im²) for a complex channel.
- **Complex channels.** A marker on a complex channel is placed by the magnitude in dB and reports the complex value of
  its point (`re`, `im`) and every [format](#vna-formats) of that point in its `formats`, without interpolation; the web
  UI shows the value in the tile's format — Z on the Smith view, as the device's markers show the trace's format.
- **Warnings.** `peak`, `min`, `next_peak`, `peak_left`, `peak_right` and `ndb` warn `point spacing above RBW / 2` when
  the x axis is in Hz and the x spacing at the marker exceeds half the RBW of the provenance (the parameter tagged
  `spectrum.rbw`); without an RBW, or on an x axis in another unit (a zero span's seconds), there is no such check.
- **Trace.** A marker carries its trace number (`trace_no`, 1–6, default 1) as on the reference instruments. The data
  it evaluates on is that trace's own channel in the processed frame — the channel of the non-blank trace with that
  number, in the frame's trace-number order — and a `channel` given instead selects the first delivered channel with
  that id, so a marker with both reads the `channel`'s data. A marker on a trace's source thus reads that trace's
  result, and one on a channel no non-blank trace sources reads the device's raw channel; a `trace_no` naming a blank
  trace reads whatever the first delivered channel with its source id is. A marker on a memory
  ([Markers on a memory](#markers-on-a-memory)) resolves its `channel` on the memory's frame as on a live frame — the
  memory's first channel when none is given — and its `trace_no` plays no role: the number a store records names where
  the memory came from and persists in its file, but no readout resolves a memory's channel by trace number.
- A marker whose `of` is not found, or resolves to another channel — another trace's channel, another `channel` or
  another memory slot — is not found either; one whose `reference` is not found, or resolves to another channel, is
  found, without `dx` and `dy`.

## Noise marker

A `noise` marker reports the noise power density at its point, the level normalised to 1 Hz. The R&S noise marker (K40
`CALCulate:MARKer<m>:FUNCtion:NOISe:RESult?`, "the noise power density at the marker position", unit per `UNIT:POWer`;
the FSH Operating Manual § "Measuring the Noise Power Density" says the calculation takes the trace pixel values, the
resolution bandwidth, the detector and the level display mode) names the feature and its inputs but **neither manual
gives the formula or the detector correction**. The formula below is ours, from the [Noise density](#rules-that-are-fixed)
rule: N = P − 10·log10(RBW · ENBW ratio) + C. The correction C = 2.51 dB for a sample detector with no averaging is the log-averaging correction — the mean of the logarithm of an exponentially distributed power sits
2.51 dB below the logarithm of its mean — not a number the manuals state; the exact correction the device applies is
measured against the FSH's own noise marker by the advanced-tier test (setup `fsh_input_10db`, quiet band, sample
and RMS detectors, [fsh.md](plugins/fsh.md) §5; on the 2026-12-14 bench −0.85 ± 1.20 dB with the sample detector and
+0.76 ± 0.80 dB with RMS, so the 2.51 dB stands): it compares the layer-2 density with the FSH's
`CALC:MARK1:FUNCtion:NOISe:RESult?` over pairs taken at the same frequency and settings and reports the mean and the
spread of the difference, and this section and `measure/` follow the measurement when it disagrees with the 2.51 dB.
The bench probe of 2026-12-14 took 16 same-sweep pairs — 8 per detector — the FSH result and the marker pixel of the
very trace it read, 10 kHz RBW, marker at 433.92 MHz over the 10 dB attenuator's floor — and measured the layer-2
minus FSH difference at −1.60 ± 1.49 dB with the sample detector (C = 2.51) and +0.51 ± 0.55 dB with the RMS detector
(C = 0), mean ± standard error: no disagreement the spreads rule out, and the RMS side's +0.5 dB is what an ENBW
ratio near 1.12 gives against the ratio 1 this section uses (the provenance carries no ENBW ratio, and the warning
names it). The FSH's own sample and RMS means agreed within 0.05 dB over the 16 same-sweep readings — the device
corrects both detectors to the same density, as the log-averaging correction asks. The FSH averages the marker pixel
and four pixels each side for its noise readout; a `noise` marker here reads the single point at its x, and the
single-pixel spread (measured σ ≈ 4.2 dB with the sample detector, 1.6 dB with the RMS) is what makes the difference
spreads large — [fsh.md](plugins/fsh.md) §5 fixes the test's tolerances from the measured spreads. It is fixed at the
x the user placed it at (like an `x` marker); it never searches. Its readout carries:

- `y`: the level P at that point, in the channel's unit (as an `x` marker reads it);
- `noise`: the density N, in the channel's unit per Hz (the browser shows it as `<unit>/Hz`, e.g. `dBm/Hz`), read from
  the frame's provenance: the RBW (`spectrum.rbw`), the ENBW ratio (`spectrum.enbw_ratio`) and the detector of the
  channel the marker reads — the parameter tagged `spectrum.detector` whose id is `trace[n].detector` for the channel
  `trace[n]` (n ≥ 2), else `detector` (device model §5 Device traces) — with the device's trace mode and averaging
  domain. A channel the schema carries no detector parameter of its own reads the `detector` parameter's provenance
  value (the stream's, trace 1's); the sim's `trace[2]`, whose detector the device fixes to `sample` (sim.md), is read
  through that fallback. On a memory the frame is the memory's and the channel the one the marker reads there, so the
  density follows the memory's provenance. No plugin carries `spectrum.enbw_ratio` in
  the provenance today — it is `shapes_data = no` (device_model.md §5), and provenance holds the `shapes_data` values
  (§6.2) — so every density uses an ENBW ratio of 1 with the warning `no ENBW ratio, using 1` (0.27 dB at the tinySA's
  and the sim's 1.065); tagging it `shapes_data` is a device-model change left to a later step.

Where the provenance lacks what the formula needs the readout says so (no guess): where the rule fixes a fallback (the
ENBW ratio) it uses it and warns, where it does not the readout carries no `noise`:

- no RBW (`spectrum.rbw` absent or not a number): no density, the warning `no RBW in the provenance`;
- no ENBW ratio: the density uses 1 and carries the warning `no ENBW ratio, using 1`;
- a detector outside `sample` and `rms` (the rule's list): no density, the warning names the detector;
- a device average (`spectrum.trace_mode` `average`): no density, the warning names the missing averaging domain — the
  correction needs it, no parameter carries it, and there is no guess;
- a complex channel: no density (the noise density is a power measure of a real channel), the warning `not a real channel`;
- a channel whose unit is plain — no power scale (the Units table of [Trace processing](#trace-processing)): no density,
  the warning `not a power unit`; the density of a dB, W or V channel is computed from the level in that unit's dB scale
  and reported in the unit per Hz.

The layer-2 trace mode is the mode of the [trace](#traces) the marker sits on (its `average` averages in power, so the
correction follows the rule above); on a memory it is the mode the memory was stored under. On a held trace — a
layer-2 `max_hold`/`min_hold` or a device hold in the provenance — the
noise marker carries no density and the warning `held trace`, as it does for an unsupported detector: a held extremum is
not a noise sample. An averaging domain the rule does not name (`voltage`) likewise carries no density and a warning. A
noise marker on a channel whose provenance the schema does not tag carries the warnings and no density.

## Frequency counter

Layer 2 does not offer a frequency counter of its own: the server's interpolated peak is the marker's own x readout
(refined by the parabola, [Markers](#markers)), and a separate field named "counter" would only repeat that readout —
the precision a counter implies is the device's 0.1 Hz, not the trace's, so offering the trace's estimate as a counter
would be fake precision. The counter is a device result, and the R&S FSH offers its own through the
`frequency_counter` action (device model §5 Device marker results, [fsh.md](plugins/fsh.md) §4): the action places
marker 1 at the asked frequency, switches `CALC:MARK1:COUNt` on, runs one sweep synchronised to its end — the manuals'
condition for a valid result — reads `CALC:MARK1:COUNt:FREQuency?` (a 0.1 Hz resolution, and completely accurate
readings only for a sine at least 20 dB above the floor, Operating Manual §3.2.6.8) and puts the marker and the
function back as it found them. The advanced-tier check of the device counter against the layer-2 interpolated peak
needs a signal at the FSH input; the bench's `fsh_input_10db` setup carries none in spectrum mode — the FSH's tracking
generator is a network-analyzer subsystem whose commands are undefined in `SAN` ([fsh.md](plugins/fsh.md) §3, bench
2026-12-14) — so on this bench the action is checked for its protocol and its no-value answers, not for its accuracy
([fsh.md](plugins/fsh.md) §5).

## Spectrum from IQ

For an `iq` stream layer 2 computes the trace stream `<stream>.spectrum` (`measure::IqSpectrum`). It is a trace like a
device's: traces, markers, averaging and hold, limits, transducers, measurements, memories and export apply to it.

- **FFT.** Windowed FFTs without overlap, of `N` samples each. The window is `rectangle`, `hann`, `blackman_harris`
  (default) or `flat_top`; its equivalent noise bandwidth (ENBW) is 1, 1.5, 2.00 or 3.77 bins. The RBW is that noise
  bandwidth in Hz, ENBW x sample rate / `N`; automatic is `N` = 4096, a requested RBW gives the nearest larger size with
  prime factors up to 11, within 64–65536, and the frame says the RBW that ran. Without overlap a burst shorter than an
  FFT that falls on the window's edge reads low.
- **Updates.** At most 30 per second of stream time; each combines every FFT of its interval, as their power mean
  (`average`) or the maximum per bin (`peak`).
- **Level.** A complex tone of amplitude `A` reads `20 log10 A` dBFS (unit `""`, full scale 1), or `20 log10 A + 10` dBm
  for a unit `V` (power `A^2 / 100` W at 50 Ω). Between two bins it reads low by up to 3.92 (rectangle), 1.42 (Hann),
  0.83 (Blackman-Harris) or 0.01 dB (flat top). Noise reads its power in the RBW, so the noise density is the level minus
  `10 log10(RBW)`; the frame carries `fft.enbw_ratio` 1.
- **Axis.** `x` is absolute frequency in Hz, rising: `center - rate/2 + i x rate / N`. The IQ's DC is the center bin.
- **Restarts.** A block with `gap`, a jump of its `sequence` or of its stream time, another settings sequence, sample
  rate or center restart the computation: no FFT spans them. A lost block marks the next frame `gap`.
- **Provenance.** The IQ block's, without the device's own RBW, detector and trace settings, plus `fft.rbw`,
  `fft.enbw_ratio`, `fft.detector`, `fft.window`, `fft.size` and `fft.averages`. Layer 2 reads the first three through the
  tags `spectrum.rbw`, `spectrum.enbw_ratio` and `spectrum.detector` (`average` is `rms`), so the noise marker and the
  band measurements work.
- **Cost.** About 135 MS/s on one core at 4096 points (Release,
  [benchmark](development/building_and_testing.md#benchmark)). Clients with equal settings on a stream share one
  computation.

## Views of IQ over time

For an `iq` stream layer 2 also computes `<stream>.time` and `<stream>.constellation` (`measure::IqView`), from the
stream's first channel, and with a [demodulation](#demodulation-of-iq) `<stream>.demod` and `<stream>.audio`. One capture
gives a frame of each; clients with equal settings share the computation.

- **Settings** (`measure.set` `iq_view`): `source`, the channel of the IQ stream (empty or absent from the block: the
  first); `span`, the time of one capture (0: 5 ms; at least 16 output samples, at most
  10 s); `offset`, where the channel filter sits, in Hz from the center (within ± half the sample rate); `bandwidth` of
  the channel filter (0: no filter, the full rate; else 1/1000 to 0.8 of the sample rate). A value outside what the rate
  allows is brought into it.
- **Channel filter.** The samples are mixed down by the offset, then pass a Kaiser-windowed sinc low-pass of 60 dB stop
  band. With `bandwidth` B and sample rate R the output rate is `R / D`, `D = floor(R / 2B)` and at least 1, so it is at
  least 2 B wherever B allows. The pass band, ± B/2, is flat within 0.02 dB. From `R/D - B/2` on (at `D` = 1: from the
  smaller of B and R/2), nothing gets through above -58 dB.
- **Time frame.** `x` in s from the capture's first sample. Channels `i`, `q`, `amplitude` (unit of the IQ, `FS` for full
  scale), `level` (dBFS, or `20 log10 A + 10` dBm for a unit `V`), `frequency` (Hz from the offset, the phase step between
  two samples) and `phase` (degrees, unwrapped over the capture, its first point within ±180). Frequency and phase of
  samples without a signal are noise and are delivered as they are.
- **Envelope.** A capture of up to 2000 output samples is delivered sample by sample. A longer one is 1000 buckets of two
  points each, the smallest and the largest value of the bucket in the order they came, for every channel by itself: a
  single sample's spike stays. The two points' `x` are bucket positions, not the samples' own times.
- **Constellation frame.** The complex channel `iq` with at most 4096 samples spread evenly over the capture.
- **Timing.** At most 30 captures per second of stream time. A capture shorter than 1/30 s is the start of each such
  interval; a longer one is delivered when it is full, and the next starts at once.
- **Restarts.** As for the spectrum: a capture never spans a gap, a jump or a change of settings, rate or center.
- **Provenance and info.** The IQ block's provenance without the device's own RBW, detector and trace settings, plus what
  ran: `iqv.span`, `iqv.offset`, `iqv.bandwidth` (the sample rate without a filter), `iqv.rate` (the output rate),
  `iqv.samples`. `info` carries what the rate allows: `iqv.span_min`, `iqv.span_max`, `iqv.offset_max`,
  `iqv.bandwidth_min`, `iqv.bandwidth_max`.
- **Cost.** On one core, in MS/s of input ([benchmark](../bench/bench.cpp)): about 115 at the full rate with an offset,
  280 with a 1 MHz filter at 61.44 MS/s, 70 with 20 MHz and 60 with the widest filter. The wider the filter, the less
  it decimates and the more each sample costs; the widest one has no margin over 61.44 MS/s.

## Demodulation of IQ

`iq_view.demod` (`am`, `fm`, `pm`; `off` by default) demodulates each capture of the views of IQ: the same offset,
channel filter and samples. The numbers come from all output samples of the capture, never from the points drawn. A
demodulated capture is at most 2^21 output samples. It is computed only while a client watches `<stream>.demod` or
`<stream>.audio` with those settings.

**Signal.** With z[n] the filtered sample and fs the output rate:

- AM: a[n] = |z[n]|, the signal m[n] = 100 (a[n] − A) / A in %, A the fitted carrier amplitude.
- FM: f[n] = arg(z[n] z*[n−1]) fs / 2π, the signal f[n] − (f0 + f1 t) in Hz.
- PM: φ[n] = the running sum of arg(z[n] z*[n−1]), the signal φ[n] − (p0 + p1 t + p2 t²) in rad.

**Carrier removal.** The modulating tone and the carrier's terms are fitted together by least squares (A, or f0 and the
drift f1, or p0, the offset p1 and the drift p2; plus one sine at the modulation rate), so a capture of a few periods
does not lose part of the modulation to the drift. Only the carrier's terms are subtracted. Without a tone the terms are
fitted alone.

**Rate.** The strongest line of the Hann-windowed spectrum of the envelope (AM) or of f[n] (FM, PM), refined by a
least-squares sine fit. It counts as a modulating tone when it is 50 times the mean bin in power and above 0.01 % of AM
depth, 1e-5 fs of FM deviation or 0.001 rad.

**Post-detection filters**, off by default: `high_pass` and `low_pass` in Hz, each a second-order Butterworth run
forward and backward, 3 dB down at its corner; `deemphasis` (FM only) 50 or 75 µs, a first-order low-pass. The numbers
and the spectrum leave out where they settle: 1.5 periods of the lowest corner at both ends and 6 time constants of the
de-emphasis at the start, at most a quarter of the capture each.

**Numbers** (`info` of both frames, `demod.<name>`), with d[n] the filtered signal:

| Name | Formula |
| --- | --- |
| `peak_pos`, `peak_neg` | max d, −min d (%, Hz or rad) |
| `half_peak` | (max d − min d) / 2 |
| `rms` | sqrt(mean d²) |
| `rate` | the tone's frequency f in Hz |
| `carrier_error` | the carrier's frequency from the filter's offset in Hz: AM arg(Σ z[n] z*[n−1]) fs / 2π, FM f0, PM p1 / 2π, at the capture's middle |
| `carrier_power` | AM 20 log10 A, else 10 log10 mean abs(z)²; dBFS, or +10 dBm for IQ in V (`demod.power_unit`) |
| `sinad` | 10 log10( Σ (d − c)² / Σ (d − c − s1)² ) dB, c the fitted constant and s1 the fitted sine at f |
| `thd` | 100 sqrt(A2² + … + AK²) / A1 %, Ak the fitted amplitude at k f, K ≤ 10 below half the rate |

**What has no number.**

- `no carrier`: no tone and the envelope is not constant (mean abs(z)⁴ / (mean abs(z)²)² of 1.5 or more; noise gives 2).
  Only `carrier_power` is given.
- A tone with fewer than two periods in the capture: `the capture is shorter than two periods of the modulation`; only
  `carrier_power` and, for AM, `carrier_error`.
- A carrier without a tone: peaks and RMS are its residual modulation; no `rate`, `sinad` or `thd`.

**Warnings** (`demod.warning`, joined by `; `): the two above, `overload`, and `the filter is narrower than the signal
needs (Carson: … kHz)` when the channel filter's bandwidth is below 2 f (AM), 2 (Δf + f) (FM) or 2 (Δφ + 1) f (PM), Δ
the fitted tone's amplitude.

**Frames.** `<stream>.demod`: the channel `demod` (`%`, `Hz` or `rad`) with `x` and the envelope of the time frame.
`<stream>.audio`: the channel `demod` (`dB%`, `dBHz` or `dBrad`: 20 log10 of a sine's peak amplitude) against Hz, the
Hann-windowed spectrum from 0 to the channel filter's bandwidth, or 4 times the low-pass, at most half the rate; at most
8192 points, each the largest of its bins. Provenance adds `iqv.demod`, `iqv.low_pass`, `iqv.high_pass`,
`iqv.deemphasis`.

**Cost.** With a 200 kHz filter and FM demodulated, one core processes 61.44 MS/s of input about twice as fast as it
arrives ([benchmark](../bench/bench.cpp)).

## Results

A client with a [trace](#traces) that processes (`average`, `max_hold`, `min_hold` or `view`), at least one marker, a
[measurement](#measurements), a trace math, a [limit line](#limit-lines), a [ripple table](#ripple-limits), a
[smoothing](#smoothing) other than 0, a [time domain](#time-domain) other than `off` or a
[delay aperture](#group-delay) other than the default ±2 points on a stream
receives, for every used frame, its own frame in place of the device's: the
[processed frame](#traces) and a `measure` field in the header with one entry per non-blank trace — its number, source,
mode, average count and counts ("k of n sweeps") — the device trace mode, the trace math, the marker readouts, the
`delay` and `unwrap` arrays, the `ripple` verdicts and, on a stream with a [time domain](#time-domain) other than `off`, the `time_domain` arrays and faults (protocol below). The top-level `trace_mode`, `average_count`, `count` and `sweeps` mirror the lowest-numbered non-blank
trace. The readouts
travel with the trace they were computed on, so a `latest` delivery that drops a frame drops its readouts with it. Every
other client receives the device's frame as encoded once for all — an S-parameter stream is the exception: it processes
with the default settings, so every client of it receives its own processed frame carrying `delay` and `unwrap`
([#group-delay](#group-delay)). A stored memory is not a frame the client receives:
its file travels with the answer of its store or load.

## Cost

Processing runs in the device's frame event, for every frame the runner delivers (so averages and holds include the
frames a `latest` delivery drops), under the server's manager mutex: per client with settings, one pass over the points
of every processing trace's source channel, one per point and enabled [transducer factor](#transducers), one per point for
the [port extension and the fixtures](#port-extension-and-fixtures), one pass per channel for the trace math when it is on, one per marker, one
per [limit line](#limit-lines), one per [ripple table](#ripple-limits), one per complex channel for the
[smoothing](#smoothing) and the group delay when a processor runs, one zero-padded FFT per complex channel for the
[time domain](#time-domain) when its mode is other than `off`, and one frame encoding. The `delay` arrays of a VNA
client add one JSON array per complex channel id to every used frame — at 4501 points and four channels they are the
binary data's size in text; VNA sweeps run at the IF bandwidth's rate, not at a spectrum analyzer's. The [input warning](#input-warning) adds one pass over the frame's real channels per frame of a
device that carries a maximum, computed once for all clients. At 10001 points, one processing trace, average, three markers and the trace math stay within the
10 ms per frame the unit test `AProcessorKeepsUpWithALargeTraceAtFrameRate` allows; every further processing trace adds
its own pass over its source channel. Measured in a Release build at 10001 points and four S-parameters, per sweep and
client: the port extension 1.5 ms, two fixtures of 1024 points 5.0 ms, both 5.0 ms; the unit test
`AFullCorrectionOfALargeTraceIsTimed` prints them. A client without settings costs nothing beyond the shared
encoding.
