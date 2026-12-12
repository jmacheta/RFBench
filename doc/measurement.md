# Measurement (layer 2)

Layer 2 computes from frames: markers, trace processing and measurements. The split between device and layer 2 is in
[architecture](architecture.md#layer-2-measurement). This document is completed in step P6 of [the plan](plan.md), after the
owner decides where layer 2 runs (server or browser).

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
