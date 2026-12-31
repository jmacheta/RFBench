# Measurements

Measurements work on the trace on the screen, in the Markers, Measure and Standards sections of the device card. They never
change the instrument's settings, with one exception: *stop on fail* stops the sweep.

## How to read a result

A result is a headline and a table: name, position, value, limit, margin and PASS or FAIL.

- **Margin** is how far you are from the limit, in dB; negative means fail.
- A value with `≤` or `≥` is a bound: the signal is in the noise, so the true value is at least that good.
- A value that cannot be computed shows the reason instead of a number.
- A level at its limit passes again only 1 dB inside it, so the verdict does not flicker on a noisy trace.

Channel measurements need a spectrum with a known RBW (all but cable loss, filter and compression); burst, gate and
AM depth need zero span. A measurement that wants an averaged trace switches the trace to average and back.

## Traces and markers

Each channel has a trace; *Add trace* makes more from the same data (up to 12). A trace can be clear/write, average, max
hold, min hold or view, with math (`-`, `+`, `*`, `/` with another trace or a memory), an offset in dB, and smoothing for
S-parameters. Four memories per trace are stored by hand and saved to files.

| Marker | Reads |
| --- | --- |
| Normal | the point you give |
| Peak, minimum, next peak, peak left or right | searched again on every sweep unless tracking is off |
| N dB | the two points a given number of dB below another marker |
| Delta | the difference to another marker |
| Noise | noise density per Hz, from the RBW and detector (sample or RMS only, or averaged; otherwise no value) |

A peak counts only if the trace falls by the *peak excursion* (6 dB) on both sides of it.

## Spectrum measurements

| Measurement | Result | Notes |
| --- | --- | --- |
| Channel power | power between start and stop, density per Hz | a window partly outside the span has no value |
| ACLR | main channel, up to 4 adjacent channels, ratios in dBc | |
| OBW | width holding a percentage of the power (99 %), or width at a number of dB below the peak | |
| CNR | carrier, noise density, C/N0 | the noise band must not overlap the carrier; the carrier window holds its noise too: C/N reads 0.4 dB high at 10 dB, 3 dB at 0 dB |
| Harmonics | level of harmonics 2 to 10 in dBc, THD | a harmonic in the noise is a bound and left out of THD |
| TOI | third-order intercept from two tones | tones are the two highest peaks unless given; the result is the mean of both sides in dB |
| Peak table | highest peaks above a threshold | without a threshold, above the noise |
| Spurious | peaks over the limits of your ranges, worst first | in the Standards section; the carrier is excluded |
| Emission mask | smallest margin in each segment | in the Standards section; limits in dBm or dBc |
| Phase noise | dBc/Hz at chosen offsets, curve, RMS jitter | within 3 dB of the noise floor the value is a bound |
| Noise figure | noise figure of the receiver, or of a device in front | needs dBm; see below |
| AM depth | modulation depth and frequency | zero span; an averaged trace flattens a modulation that is not triggered |
| Burst power | power on and off, rise, fall, width, period, duty cycle | zero span; needs two whole bursts for period; width is the first burst's, the duty cycle that of all whole periods; the power is the mean of all points over the threshold |
| Gate | mean, peak and minimum inside a time gate | zero span |
| Cable loss | one-way loss from the reflection of an open or short at the far end | S11 or S22 |
| Filter | bandwidth, center, Q, insertion loss | S21 or S12 |
| Compression | input level where the gain drops by 1 dB | a VNA power sweep |

A spurious range or mask segment has no verdict when nothing of it was looked at: it lies in the line at 0 Hz of the
sweep, inside the excluded range around the carrier, or between two points. Partly hidden by that line, it can only fail.
A limit's bandwidth near an edge is taken inside the range and the span.

**Noise figure:** end the input in 50 ohm at room temperature. Alone this gives the receiver's own figure. With a device of
known gain in front it gives both; enter the receiver's own figure, measured first, to remove it. Signals in the window
count as noise.

**Noise:** harmonics, TOI and the peak table only count signals that stand clearly above the noise.

## Time signals and IQ

A device with IQ also shows a spectrum, waterfall, I/Q and amplitude against time, constellation, CCDF and demodulation
(AM, FM, PM) with depth or deviation, rate, SINAD and THD. No numbers are given when there is no tone to lock to, or less
than two periods fit in the capture. The CCDF reads the levels above the average that 10, 1, 0.1 and 0.01 % of the
samples exceed, as far as the capture has samples for them.

## Limit lines and ripple

Add a limit line in the Measure section (up to 8), by points or from a JSON or CSV file. A line is upper or lower and
absolute, or relative to the reference level or a marker. It is judged only where the trace is in the line's unit and
range; otherwise it says why.

A point without a value is not measured, in every verdict: a failure elsewhere stands, but nothing passes that speaks of
such a point. That holds for the points a running sweep has not reached yet, too.

The line is colored piece by piece:

| Color | Meaning |
| --- | --- |
| green | at least 6 dB of margin |
| amber | passes with less than 6 dB |
| red | fails |
| grey | not judged |

The words PASS and FAIL are always shown too. A line in a unit that is not dB has no amber. *Stop on fail* stops the sweep.

**Ripple** tables limit the peak-to-peak variation in frequency bands, for S-parameters and levels.

A **time domain** view of S-parameters shows the reflection along distance, with gating and distance to fault. Low-pass
modes need a sweep that starts at its step (not possible on a LibreVNA from 0 Hz).

**Transducers** correct for cables, preamplifiers and antennas from a table of frequency and dB (an antenna factor gives
dBµV/m). They need a frequency axis or a zero span, and a warning says so where they are left off. **Level offset** adds a fixed number of dB, for example 20 for an attenuator in front.

## Monitoring

**Monitor** (Measure section, on a swept spectrum) watches the trace for hours and lists every time it goes over a limit
line, or over a level threshold when there is none: time, duration, frequency, level and margin. It goes on when the
page is closed. It does not set the device: change a setting and it watches the new sweep.

A signal stays one event until it has been below the limit for the hold time (2 s) by more than the hysteresis (1 dB);
both are under **More**. The bar above the list shows the worst margin over time, green from 6 dB, amber below, red over
the limit. A change of the frequency range, or missing sweeps, is noted in the list.

## Standards

Standards run a whole test: several sweeps with the RBW and detector that the standard asks for, limits, and a result you
can export. Choose them in the Standards section of a swept analyzer.

| Standard | Versions | Tests |
| --- | --- | --- |
| EN 300 113 | V3.1.1 | adjacent and alternate channel power (12.5, 20, 25 kHz), spurious transmit and receive |
| EN 300 220-2 | V3.3.1, V3.2.1, V3.1.1 | spurious transmit and receive, out of band, band edge, adjacent channel power, occupied bandwidth |
| EN 300 328 | V2.2.2, V2.1.1 | spurious transmit and receive, out of band, occupied bandwidth |
| EN 300 440 | V2.2.1 | spurious transmit and receive, occupied bandwidth |
| EN 301 893 | V2.2.1 | spurious transmit and receive, spectral mask (continuous, burst), occupied bandwidth (sub-band 1; sub-bands 2 and 3) |
| FCC 15.247 | 85 FR 18149 | out of band, with peak power (20 dB) or RMS power (30 dB), 6 dB bandwidth |
| ITU-R SM.329 | 13 | spurious: category A, category B short range, category B land mobile |

Only what a spectrum analyzer can measure this way is included. Check the standard itself before you rely on a verdict.

### Running a test

1. Pick the standard, version and test. Enter the carrier, channel width or band it asks for. Set the cable loss as
   level offset (antennas and cables as transducers).
2. Choose the steps, and if you like an overall *From* and *To*.
3. The time the test will take is shown once the server has timed a sweep. *RBW* **10 kHz throughout** sweeps the RMS
   steps with 10 kHz and sums each limit's bandwidth from it: one even trace, on some receivers about as fast. Steady
   signals read the same; with max hold a pulsed one may read high.
4. *Start*. The strip above the plot shows each step, the time left and the verdict. *Stop* and *Continue* work at any
   time, and a step's menu lets you measure it again.

The result is a spectrum with the limit lines drawn over it, emissions as diamonds (hollow until measured again, red over
the limit), and a table you can export as CSV. It is judged in dBm. Limits are colored as above; here amber means within
the margin in which the final measurement is made.

A range the device cannot reach is not measured, and the verdict covers what was. Warnings say when the input is too
high, the sweep uncalibrated, a window not swept whole, a setting missing on the device, or the noise too close to the
limit (less than 12 dB below it).

An occupied bandwidth over a window swept in part can fail but not pass; over points without a value it has no verdict.

Each finished step is judged once. An emission near or over its limit is measured again, in zero span where the device and
the standard allow it; that result replaces the first one.
Of more than 32 emissions in a window the rest is not measured again: one over its limit fails the step, one near it leaves
the step without a pass.

### Your own limits as JSON

*Custom* starts an empty profile; *Copy to Custom* makes a copy of a standard that you can edit. *Import* and *Export* move
it as JSON. An imported profile is always *Custom*, also one saved from a standard:

```json
{"standard": "", "version": "", "test": "Custom",
 "inputs": [{"id": "width", "label": "Channel width", "min": 100}],
 "limits": [{"start": 30e6, "stop": 1e9, "level": -36, "unit": "dBm", "bandwidth": 100e3, "from": "zero"}],
 "steps": [
  {"id": "s1", "action": "sweep", "start": 30e6, "stop": 1e9,
   "conditions": {"rbw": 100e3, "vbw_ratio": 3, "detector": "peak", "trace_mode": "max_hold", "sweeps": 10}},
  {"id": "final", "action": "remeasure", "within": 6,
   "conditions": {"detector": "rms", "zero_span": true, "sweep_time": 0.03}}]}
```

| Field | Meaning |
| --- | --- |
| `action` | `power` (the channel power that limits in dBc refer to), `sweep`, `obw`, `remeasure` |
| `start`, `stop` | Hz, or `{"widths": 2.5, "at_least": 100000}` in channel widths |
| `from` | `zero` (default), `carrier` (both sides of it), `channel` or `band` (outwards from its edges) |
| `level`, `level_stop` | the limit at `start` and at `stop` |
| `unit` | `dBm`, `dBµV`, `dBmV` or `dBc` |
| `or_dbc` | a second limit against the carrier; the higher one counts |
| `or_dbm` | of a level in `dBc`: a second, absolute limit; the higher one counts |
| `bandwidth` | what the level is per; default the RBW of the step |
| `exclude` | `{"from": "carrier" or "band", "widths", "at_least"}`: a range to leave out |
| `within`, `on_above` | of `remeasure`: how close to the limit (dB) an emission is measured again; in zero span, the part of the sweep that counts |
| `percent`, `inside` | of `obw`: the power share (99), and `width`, `channel` or `band` it must fit in |
| `down_db` | of `obw`, instead of `percent`: the width between the outermost points this many dB under the peak |
| `min_width` | of `obw` with `inside`: the narrowest that passes, Hz or widths |
| `highest` | of `power`: the reference is the highest point, not the channel power |
| `conditions` | `rbw`, `vbw_ratio`, `sweep_time`, `attenuation`, `ref_level`, `detector`, `trace_mode`, `sweeps`, `zero_span`; absent means as the device has it |

A limit or step that the channel width leaves without a range, or a bandwidth under 1 Hz, is refused. An empty limit is
left out only where other limits counted from the same place reach its `stop`.

At most 64 steps and 64 limits. Any other key is refused. Any condition can be `{"input": "<id>"}` to be asked for before the start. The inputs
`carrier`, `width`, `band_start` and `band_stop` are asked for where the profile uses them.
