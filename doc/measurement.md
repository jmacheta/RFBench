# Measurement (layer 2)

Layer 2 computes from frames: markers, trace processing and measurements. The split between device and layer 2 is in
[architecture](architecture.md#layer-2-measurement). It runs in the server (owner, 2026-12-13): the library `measure/`
(`rfbench_measure`, namespace `rfbench::measure`) computes, the server keeps the state and speaks
[the protocol](protocol.md#layer-2), the web UI shows the results ([web UI](webui.md#layer-2)). Nothing in it is
device-specific: it reads the frame, the schema's tags and the provenance.

## Rules that are fixed

- Inputs are frames with provenance (`device_model.md` §6). A function that needs a parameter value takes it from the frame's
  provenance through its tag, never from the current device values.
- Only complete frames whose settings sequence is at least the one of the last write are used.
- Trace averaging is done in power: convert the level to linear power in the frame's unit, average, convert back.
- Max/min hold detects missed sweeps from `device_sweep_count` when the device has one, otherwise from a jump in `sequence`
  (frames dropped on the way); a gap marks the held trace incomplete ("k of n sweeps").
  Holding or averaging on top of a device hold or average (provenance `spectrum.trace_mode` other than `clear_write`)
  happens only when the user asks, and is labeled.
- Noise density: N = P − 10·log10(RBW · ENBW ratio) + C, with the correction C from the provenance:
  - detector `sample` and no averaging, or averaging in the `log` domain (device or layer 2 on dB values): C = 2.51 dB;
  - detector `rms`, or averaging in the `power` domain: C = 0;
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

Each client keeps its own layer-2 settings and state per (device, trace stream): the trace mode, the average count, the
peak excursion, the markers, the places of markers that do not track, the running average or hold and the memory slots
([Memory traces](#memory-traces)). Two browser tabs on one device are two users at two screens: one tab's reset or
average count never changes what the other sees, and nothing a watcher does touches the controller's view. The state is
dropped when the client unwatches the device or disconnects; the client sends its settings again after a new watch.

## Trace processing

The trace mode of layer 2 is one of `clear_write` (no processing), `average`, `max_hold`, `min_hold`, the names of the
device model's `spectrum.trace_mode` `tag_value`s.

- **Frames used.** A frame is used when it is complete, has no `y` axis and its settings sequence is not below the
  device's current one (the last write's). A frame not used goes to the client unprocessed (without `measure`, protocol
  below) and leaves the state as it is.
- **Restart.** The average or hold restarts — count and sweep counter back to zero — on `measure.reset`, on a change of
  the trace mode or the average count, and when a used frame differs from the previous one in what the result depends
  on: the x axis (its unit, its form — grid or points — its count, and for a grid its start and stop, for points its
  values), the channels (ids, units, complex or not) or the provenance (window, RBW,
  detector, level unit and every other `shapes_data` value). A window, RBW or unit change thus restarts it.
- **Average.** Per point and channel, the level becomes linear power p by the channel unit, the running mean is
  `avg += (p − avg) / min(k, N)` for the k-th frame since the restart, and the result converts back to the unit. Up to N
  frames this is the plain mean; after N it is an exponential average with weight 1/N, as analyzers do. N is 2–10000.
- **Hold.** Per point and channel the largest (`max_hold`) or smallest (`min_hold`) value since the restart, compared in
  the frame's unit (every conversion below is monotonic).
- **Sweep counter.** After a restart the first used frame counts 1 frame and 1 sweep. Each later used frame adds 1 frame
  and `device_sweep_count − previous` sweeps when both frames carry the counter and it rose, otherwise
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
  option's `tag_value`), the result names it, and the web UI labels the trace ("max hold on device max hold"). A device
  that holds or averages itself (the soapy plugin's `trace[1].mode`, the sim's) and layer 2 are independent: the device
  panel sets one, the Measure key the other.

## Memory traces

A memory is a slot that holds a copy of one processed trace: the frame layer 2 processed for the client — after
averaging or hold, before the trace math — with its provenance, time and the layer-2 trace mode it was processed under.
The slots are **MEM1–MEM4**, four per client and trace stream. The count follows the front panels of the
[survey](analyzer_features.md): the R&S FSH keeps one memory trace per live trace (two traces, two memories, both white
— Operating Manual §3.2.5.4), and the survey's largest trace count is four (Siglent, Rigol and FieldFox), so four slots
cover every instrument in the survey; MEM1 serves the FSH's one-memory use as the memory of the live trace — no slot is
special in the design. The names are MEM1–MEM4, not M1–M4: the marker
names `M1`, `M2`, … belong to the markers ([Markers](#markers)), and one namespace per kind keeps the marker table and
the provenance line unambiguous. The slots belong to the client, like the rest of the layer-2 state: two tabs are two
users at two screens, so one tab's store, clear or math never changes what the other sees. The slots are the client's
state per (device, stream) and survive a `measure.set` that ends the processing (clear/write without markers and no
math); they are dropped when the client unwatches the device or disconnects, and a new watch starts with none — the
client sends its settings again after it. Persistence across sessions is the file below, not the slot: the file survives
a reload and a server restart, the slot does not — after a reload the user loads the file again.

- **Store.** `measure.store` replaces the slot's previous content with the last frame layer 2 processed for the client
  on that stream — the processed trace after averaging or hold, before the trace math, or the device's frame when layer
  2 processed none, recorded under `clear_write` — and answers with the slot's file; with no frame yet it is refused
  with `no frame yet`. Storing into
  the slot the math names is allowed: the memory holds the trace before the math, so the math keeps comparing against
  it.
- **Clear.** `measure.clear` empties the slot.
- **Shown.** Which slots are drawn beside the live trace is the browser's choice per session (the Measure key's Show
  checkboxes); a stored slot's file travels with the answer of its store or load, so a view draws what the session
  shows without asking the server again.
- **Save and load.** A slot is saved to a file and loaded back. The file is one binary frame message — the protocol's
  frame encoding ([protocol.md#binary-frames](protocol.md#binary-frames)) of the stored frame, with the `measure`
  header exactly the slot's trace mode and nothing else (`{"trace_mode": "max_hold"}`; a file without it loads as
  clear/write), so the file is a pure function of the stored frame and mode and the save → load round trip is
  byte-exact. It is lossless for the slot — the trace as delivered (float32, the x axis, the channels, the provenance
  and the times in the header) and the layer-2 trace mode — so a memory survives a reload and a server restart through
  the file; CSV and Touchstone export stay Q11. `measure.save` answers with the slot's file (base64); `measure.load`
  parses the file — the mode from the header JSON, the frame with the frame decoder — stores them into the slot, and
  answers with the stored frame's file. A file that is not a frame message, whose `stream` is not the stream named in
  the request, whose channels do not match the stream's — the ids in the schema stream's order, and the units and
  complex-or-not of the device's last frame on that stream when it has one — or one whose frame is 2-D (carries a `y`
  axis), is refused with the reason; the device id in the file is ignored — a file names a stream, not a session.
  `measure.save` on a slot that holds no trace is refused with `memory MEM1 holds no trace` (the slot's name in place of
  MEM1).

## Trace math

The trace math replaces the displayed live trace with the difference or the ratio to a memory, as the R&S trace
mathematics do (`CALCulate:MATH` "relating traces to trace 1", K40 §7.2.5; the front panel subtracts the memory trace
from the live trace and vice versa, Operating Manual §3.2.5.5). The setting `memory_math` names the slot (MEM1–MEM4)
or is none; the operation follows the channel:

- **A real channel** (a dB, `W` or `V` unit): the result is the difference of the two levels on the dB scale —
  `to_db(data) − to_db(memory)` — in `dB`: for a dB unit the plain difference of the values, for `W` 10·log10 of the
  power ratio, for `V` 20·log10 of the voltage ratio. This is the normalisation of a real trace (data − memory).
- **A complex channel** (an S-parameter): the result is `data / memory`, complex, in no unit (`""`, as an S-parameter
  channel): the uncalibrated thru normalisation, what the VNA's memory division gives. A memory point of zero gives an
  infinite or NaN value, carried as it is in the frame's float32 data.
- **A plain unit**: the plain difference of the values, in the channel's unit (the marker Delta rule of
  [Markers](#markers)).

The result frame keeps the live frame's x axis and provenance — the math is a display transform, not a new
measurement; the memory's own provenance and time travel with the memory trace. The result frame's channels carry the
unit `dB` (a real channel with a dB, `W` or `V` scale), `""` (a complex channel) or the channel's own unit (a plain
one), and a marker readout's `unit` follows the trace it was evaluated on — the result frame for a marker on the live
trace, the memory's channel for one on a memory — so the marker table and the plot's axis show the difference. Markers
evaluate on the result like on any processed trace.

**The x axis and the channels must match.** The math needs the memory's x axis to equal the frame's — the same unit,
the same form (grid or points), the same count, and for a grid the same start and stop, for points the same values —
and its channels to equal the frame's: the ids in order, the units and complex-or-not, the [restart
rule](#trace-processing)'s axis and channel checks. The comparisons are exact (the same doubles), as both frames come
from the same device settings. When either does not match, the math is not applied to that frame and the header's
`memory_math` carries the reason — `the memory's x axis does not match the frame's` or `the memory's channels do not
match the frame's`; there is no interpolation guess. The FSH manuals state no interpolation for the trace math: the
memory trace is a bitmap and modifications to measurement settings like span or reference level are not reflected in it
(Operating Manual §3.2.5.4), so a mismatched memory is a refusal, not a resample. A slot that holds no trace carries the
reason `memory MEM1 holds no trace` (the slot's name in place of MEM1).

### Markers on a memory

A marker may sit on a memory trace: its `trace` field names the slot (`""` — the default — is the live trace). The
server evaluates it on the memory's channels, with the memory's provenance and the layer-2 trace mode the memory was
delivered under — the [noise rules](#noise-marker) (held trace, the average correction) apply under that mode — and the
readout says which trace it is on. A marker on a slot that holds no trace is not found, with the warning
`memory MEM1 holds no trace` (the slot's name in place of MEM1). `of` and `reference` name markers on the same trace
only: a marker whose `of` lies on another trace is not found, as one on another channel is (the last rule of
[Markers](#markers)).

## Markers

A marker is a rule evaluated on every used frame, on the processed trace of one channel (default: the stream's first).
Markers are listed in order, and a marker refers only to markers before it.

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
  its point (`re`, `im`), without interpolation; the browser formats it (log magnitude, phase, SWR, Smith), as it
  formats the trace.
- **Warnings.** `peak`, `min`, `next_peak`, `peak_left`, `peak_right` and `ndb` warn `point spacing above RBW / 2` when
  the x axis is in Hz and the x spacing at the marker exceeds half the RBW of the provenance (the parameter tagged
  `spectrum.rbw`); without an RBW, or on an x axis in another unit (a zero span's seconds), there is no such check.
- A marker whose `of` is not found, or lies on another channel, is not found either; one whose `reference` is not found
  is found, without `dx` and `dy`.

## Noise marker

A `noise` marker reports the noise power density at its point, the level normalised to 1 Hz. The R&S noise marker (K40
`CALCulate:MARKer<m>:FUNCtion:NOISe:RESult?`, "the noise power density at the marker position", unit per `UNIT:POWer`;
the FSH Operating Manual § "Measuring the Noise Power Density" says the calculation takes the trace pixel values, the
resolution bandwidth, the detector and the level display mode) names the feature and its inputs but **neither manual
gives the formula or the detector correction**. The formula below is ours, from the [Noise density](#rules-that-are-fixed)
rule: N = P − 10·log10(RBW · ENBW ratio) + C. The correction C = 2.51 dB for a sample detector with no averaging or a
log-domain average is the log-averaging correction — the mean of the logarithm of an exponentially distributed power sits
2.51 dB below the logarithm of its mean — not a number the manuals state; the exact correction the device applies is
measured against the FSH's own noise marker by the Q7k advanced-tier test (setup `fsh_input_10db`, quiet band, sample
and RMS detectors, [fsh.md](plugins/fsh.md) §5 — written, not run on the bench yet, the hardware having gone away on
the 2026-12-14 evening): it compares the layer-2 density with the FSH's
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
  the frame's provenance: the RBW (`spectrum.rbw`), the ENBW ratio (`spectrum.enbw_ratio`) and the detector
  (`spectrum.detector`), with the device's trace mode and averaging domain. No plugin carries `spectrum.enbw_ratio` in
  the provenance today — it is `shapes_data = no` (device_model.md §5), and provenance holds the `shapes_data` values
  (§6.2) — so every density uses an ENBW ratio of 1 with the warning `no ENBW ratio, using 1` (0.27 dB at the tinySA's
  and the sim's 1.065); tagging it `shapes_data` is a device-model change left to a later step.

Where the provenance lacks what the formula needs the readout says so (no guess): where the rule fixes a fallback (the
ENBW ratio) it uses it and warns, where it does not the readout carries no `noise`:

- no RBW (`spectrum.rbw` absent or not a number): no density, the warning `no RBW in the provenance`;
- no ENBW ratio: the density uses 1 and carries the warning `no ENBW ratio, using 1`;
- a detector outside `sample` and `rms` (the rule's list): no density, the warning names the detector;
- a device average whose averaging domain the provenance does not carry (no plugin tags `spectrum.average_domain`
  today): no density, the warning names the missing domain — the correction needs it and there is no guess;
- a complex channel: no density (the noise density is a power measure of a real channel), the warning `not a real channel`;
- a channel whose unit is plain — no power scale (the Units table of [Trace processing](#trace-processing)): no density,
  the warning `not a power unit`; the density of a dB, W or V channel is computed from the level in that unit's dB scale
  and reported in the unit per Hz.

The layer-2 trace mode is the mode the frame was processed under (its `average` averages in power, so the correction
follows the rule above). On a held trace — a layer-2 `max_hold`/`min_hold` or a device hold in the provenance — the
noise marker carries no density and the warning `held trace`, as it does for an unsupported detector: a held extremum is
not a noise sample. An averaging domain the rule does not name (`voltage`) likewise carries no density and a warning. A
noise marker on a channel whose provenance the schema does not tag carries the warnings and no density.

## Frequency counter

Q5 does not offer a frequency counter of its own: the server's interpolated peak is the marker's own x readout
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

## Results

A client with a trace mode other than `clear_write`, at least one marker or a trace math on a stream receives, for every
used frame, its own frame in place of the device's: the processed channels and a `measure` field in the header with the
trace mode, the counts, the device trace mode, the trace math and the marker readouts (protocol below). The readouts
travel with the trace they were computed on, so a `latest` delivery that drops a frame drops its readouts with it. Every
other client receives the device's frame as encoded once for all. A stored memory is not a frame the client receives:
its file travels with the answer of its store or load.

## Cost

Processing runs in the device's frame event, for every frame the runner delivers (so averages and holds include the
frames a `latest` delivery drops), under the server's manager mutex: per client with settings, one pass over the points
per channel for the processing, one pass per channel for the trace math when it is on, one per marker, and one frame
encoding. At 10001 points, average, three markers and the trace math stay within the 10 ms per frame the unit test
`AProcessorKeepsUpWithALargeTraceAtFrameRate` allows. A client without settings costs nothing beyond the shared
encoding.
