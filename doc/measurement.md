# Measurement (layer 2)

Layer 2 computes from frames: markers, trace processing and measurements. The split between device and layer 2 is in
[architecture](architecture.md#layer-2-measurement). This document is completed in step P6 of [the plan](plan.md), after the
owner decides where layer 2 runs (server or browser).

## Rules that are fixed

- Inputs are frames with provenance (`device_model.md` §6). A function that needs a parameter value takes it from the frame's
  provenance through its tag, never from the current device values.
- Only complete frames whose settings sequence is at least the one of the last write are used.
- Trace averaging is done in power: convert dBm to mW, average, convert back.
- Max/min hold compares `device_sweep_count` of consecutive frames; a gap marks the held trace incomplete ("k of n sweeps").
  Holding or averaging on top of a device hold or average (provenance `spectrum.trace_mode` other than `clear_write`)
  happens only when the user asks, and is labeled.
- Noise density: P − 10·log10(RBW · ENBW ratio), plus 2.51 dB when the detector is `sample` or the averaging domain is `log`.
  Without an ENBW ratio in the provenance the result carries a warning.
- Peak interpolation: parabola through the dB values of the peak and its two neighbors; N dB down: linear interpolation;
  both warn when the point spacing exceeds RBW / 2.
- A measurement is a function from frames and its parameters to a result and warnings. It never changes device settings.
