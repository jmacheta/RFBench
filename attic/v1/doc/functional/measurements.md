# Measurements

The API server and the GUI that present most of these are frozen: built only with `RFBENCH_SERVER=ON`
([the MVP plan](../development/mvp_plan.md)).

## How a measurement runs

A measurement takes its parameters (for channel power: center, bandwidth, integration method), sets the instrument up,
acquires the data and returns a result with the values, the trace it used and the applied settings. Every measurement
has a host implementation that works on any instrument with the capabilities it needs. When the instrument offers the
same measurement natively, the user chooses; the native one is the default where it is more accurate (a swept
analyzer's ACP with its own noise correction), and the result says which ran.

Markers, peak search and limit lines are computed by the engine on any trace and never use the instrument's markers.

## Catalog

Needs: **T** a spectrum trace, **IQ** complex samples, **TG** a tracking generator, **VNA** S-parameters, **+** extra
hardware. The SDR column says whether the measurement is meaningful on a calibrated SDR: ✅ yes, ⚠️ limited by its
dynamic range or spurs, ❌ no, – not applicable. The phase of each measurement is owned here; the
[roadmap](../roadmap.md) describes the phases.

### Spectrum and markers

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Spectrum with trace modes (clear/write, max hold, min hold, average) | T | ✅ | 1 |
| Spectrogram and waterfall | T or IQ | ✅ | 1 |
| Persistence spectrum (the instrument's DPX, or computed from IQ) | IQ | ✅ | 2 |
| Trace math (A−B, normalization) and stored reference traces | T | ✅ | 1 |
| Markers: normal, delta, peak search, next peak, peak table | T | ✅ | 1 |
| Noise marker (dBm/Hz) and band power marker | T | ✅ | 1 |
| Limit lines and masks with pass/fail | T | ✅ | 1 |
| Wideband scan with stitched segments | T | ✅ | 1 |

### Power and occupancy

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Channel power, power spectral density | T | ✅ | 1 |
| Occupied bandwidth (power percentage, x dB down) | T | ✅ | 1 |
| Adjacent channel power (ACP, ACLR), multi-carrier | T | ⚠️ | 2 |
| Spectrum emission mask | T | ⚠️ | 2 |
| SNR, CNR | T | ✅ | 1 |
| Spectrum occupancy and survey over time, with alarms | T | ✅ | 2 |
| Time-domain power (zero span), burst power, rise and fall time | IQ or zero-span T | ✅ | 2 |
| CCDF, APD, PAPR | IQ | ✅ | 2 |

### Distortion and spurious

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Harmonics and THD | T | ⚠️ | 2 |
| Third-order intercept (TOI, IP3) | T | ⚠️ | 2 |
| Spurious search against a limit table | T | ⚠️ | 2 |
| Phase noise from the spectrum (offset table, dBc/Hz) | T | ❌ | 3 |

### Frequency and modulation

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Frequency counter, drift over time | T or IQ | ✅ with an external reference | 2 |
| AM depth, FM deviation | IQ | ✅ | 3 |
| Frequency mask trigger and event recording | IQ | ✅ | 3 |

### EMC pre-compliance

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Scan over CISPR bands with CISPR bandwidths and peak, quasi-peak and CISPR-average detectors | T or IQ | ⚠️ | 2 |
| Field strength with antenna, cable and preamplifier factor tables (dBµV/m) | T | ⚠️ | 2 |
| Final measurement at the highest peaks with the quasi-peak detector | T or IQ | ⚠️ | 2 |

Quasi-peak and CISPR-average detection is computed from IQ by the engine where the analyzer lacks it. Results are
labeled pre-compliance.

### Networks

| Measurement | Needs | SDR | Phase |
| --- | --- | --- | --- |
| Scalar transmission (filter response, cable loss) with normalization | T + TG | ✅ with TX | 1 |
| Scalar transmission with a stepped signal generator instead of a tracking generator | T + source | ✅ | 2 |
| Scalar return loss and VSWR with a directional bridge | T + TG + | ⚠️ | 2 |
| S-parameters with the instrument's calibration: log magnitude, phase, group delay, Smith chart, VSWR | VNA | – | 2 |
| Time domain (TDR) and distance to fault from S11 | VNA | – | 2 |
| Host-side VNA calibration (SOL, SOLT) and de-embedding | VNA | – | 3 |
| Noise figure and gain by the Y-factor method | T + noise source | ⚠️ | 3 |

## Host implementations

The engine computes these on any spectrum trace, in the [API](api.md#measurements-and-limit-lines) and the GUI. Each point
of a trace stands for the power in the trace's ENBW at its frequency:

- **channel power** is the mean power of the points within the band times the bandwidth over the ENBW, so that a flat noise floor
  integrates to its density times the bandwidth whatever the point spacing; the density is the power over the bandwidth. A band
  narrower than a point takes the nearest point. Noise-like signals read right with the RMS or average detector; a peak detector
  reads them high. The noise floor it is compared with is the level a tenth of the trace's points lie below, over the same bandwidth;
- **occupied bandwidth** gives each point's power evenly to its step and finds the band that leaves (100 − percent) / 2 of the power
  of the band analyzed below and above it; the x dB bandwidth runs between the points where the level first falls x dB below the
  highest point on either side, interpolated in frequency, and is left out when it does not fall that far within the band;
- **SNR and CNR** are the signal (the channel power of its band, or the level of its point without a band) over the channel power
  of the noise band; with the defaults, a carrier's level is compared with the noise in one ENBW, and a band with the noise in the
  same bandwidth;
- the **band power marker** is the channel power of its span;
- **limit lines** are tested at every point within their frequencies, interpolated linearly between their points;
- **trace math** subtracts a stored reference trace of the same frequencies in dB and adds an offset, and the markers,
  measurements and limit lines of the client that set it see the result.

## Accuracy

The engine reports what limits a result instead of hiding it: overload and UNCAL flags, the calibration state, the
noise floor next to a measured level (a channel power within 10 dB of the noise floor is flagged), and the RBW and
detector used. A measurement whose parameters the instrument cannot honor (an OBW span the analyzer cannot reach) fails
with the reason rather than returning a degraded value.
