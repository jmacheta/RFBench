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
  in the provenance the result uses 1 and carries a warning.
- Peak interpolation: parabola through the dB values of the peak and its two neighbors; N dB down: linear interpolation;
  both warn when the point spacing exceeds RBW / 2.
- A measurement is a function from frames and its parameters to a result and warnings. It never changes device settings.

## State: per client and stream

Each client keeps its own layer-2 settings and state per (device, trace stream): the trace mode, the average count, the
peak excursion, the markers, the places of markers that do not track and the running average or hold. Two browser tabs
on one device are two users at two screens: one tab's reset or average count never changes what the other sees, and
nothing a watcher does touches the controller's view. The state is dropped when the client unwatches the device or
disconnects; the client sends its settings again after a new watch.

## Trace processing

The trace mode of layer 2 is one of `clear_write` (no processing), `average`, `max_hold`, `min_hold`, the names of the
device model's `spectrum.trace_mode` `tag_value`s.

- **Frames used.** A frame is used when it is complete, has no `y` axis and its settings sequence is not below the
  device's current one (the last write's). A frame not used goes to the client unprocessed (without `measure`, protocol
  below) and leaves the state as it is.
- **Restart.** The average or hold restarts — count and sweep counter back to zero — on `measure.reset`, on a change of
  the trace mode or the average count, and when a used frame differs from the previous one in what the result depends
  on: the x axis (grid or points, unit), the channels (ids, units, complex or not) or the provenance (window, RBW,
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

## Markers

A marker is a rule evaluated on every used frame, on the processed trace of one channel (default: the stream's first).
Markers are listed in order, and a marker refers only to markers before it.

| Kind | Placed at |
| --- | --- |
| `x` | the point nearest to `x` (the frame's x unit); not found, with the warning `out of window`, when `x` lies outside the x range |
| `peak` | the highest point; on a plateau (equal neighbouring points) the middle of the first highest run |
| `next_peak` | the next peak below the marker `of`: the local maxima (runs of equal points whose neighbours, or the trace edge, are lower) ordered by level, then x; the first that stands out by the peak excursion after the run that holds `of`, or, when `of` is not a peak, below its level; not found when none is left |
| `ndb` | the two points where the level falls `db` (> 0) below the marker `of`, searched outward from it, each interpolated linearly between the last point above and the first at or below; not found when either side never falls that far |

- **Peak excursion.** A local maximum stands out by the excursion E (dB, ≥ 0, default 6) when, on each side, the level
  falls to E below it or lower before it rises above the maximum's level or the trace ends; a side without points (the
  maximum at the trace edge) does not count. This is the analyzers' peak excursion (the drop to the lowest point between
  the peak and the next higher one); `peak` ignores it, and E = 0 counts every local maximum.
- **Track.** A `peak` or `next_peak` marker tracks by default: its search runs on every frame. One that does not track
  is searched on the first frame where it is found and from then on is an `x` marker at the x it found; the search runs
  again when `measure.set` changes the marker, and after a new watch.
- **Interpolation.** `peak` and `next_peak` are refined by the parabola through the dB values of the point and its two
  neighbours; a point at the trace edge or on a plateau keeps its own x and level. `x` reads the point's value.
- **Delta.** A marker with `reference` also reports `dx` = x − x_ref and `dy` = level − level_ref in dB (for a unit
  outside the dB, `W` and `V` rows above: the plain difference).
- **Levels and dB.** Searches compare dB values: the unit's level for a dB unit, 10·log10 for `W`, 20·log10 for `V`, the
  value for any other unit, and 10·log10(re² + im²) for a complex channel.
- **Complex channels.** A marker on a complex channel is placed by the magnitude in dB and reports the complex value of
  its point (`re`, `im`), without interpolation; the browser formats it (log magnitude, phase, SWR, Smith), as it
  formats the trace.
- **Warnings.** `peak`, `next_peak` and `ndb` warn `point spacing above RBW / 2` when the x spacing at the marker exceeds
  half the RBW of the provenance (the parameter tagged `spectrum.rbw`); without an RBW there is no such check.
- A marker whose `of` is not found, or lies on another channel, is not found either; one whose `reference` is not found
  is found, without `dx` and `dy`.

## Results

A client with a trace mode other than `clear_write` or at least one marker on a stream receives, for every used frame,
its own frame in place of the device's: the processed channels and a `measure` field in the header with the trace mode,
the counts, the device trace mode and the marker readouts (protocol below). The readouts travel with the trace they were
computed on, so a `latest` delivery that drops a frame drops its readouts with it. Every other client receives the
device's frame as encoded once for all.

## Cost

Processing runs in the device's frame event, for every frame the runner delivers (so averages and holds include the
frames a `latest` delivery drops), under the server's manager mutex: per client with settings, one pass over the points
per channel for the processing, one per marker, and one frame encoding. At 10001 points, average and three markers
take 0.8 ms per frame in a debug build (unit test `AProcessorKeepsUpWithALargeTraceAtFrameRate`, which allows 10 ms). A client without settings costs nothing
beyond the shared encoding.
