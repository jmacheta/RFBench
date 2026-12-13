# Research for step Q9: EMI receiver and advanced measurements

Documents only (nothing in code, plugins or devices). The owner chooses the scope below; the order is by value for a user who replaces the front panel.

| File | Content |
| --- | --- |
| [emi.md](emi.md) | EMI receivers and options (R&S, Keysight, Rigol, Siglent, Tekbox, Signal Hound), CISPR detectors and bandwidths, scan flow, limits of the standards, transducers, LISN, overload, reports, what our devices can do |
| [measurements.md](measurements.md) | spectrum analyzer and VNA measurements and limit features: algorithm, inputs, our devices, device cross-check |

Common finding: nearly everything is a layer-2 function of frames the plugins already deliver (trace with RBW and detector in provenance, complex S). Three things need other work first:
zero span (Q3), IQ (Q10) and, for a real EMI final measurement, a "dwell at one frequency" capability (FSH receiver mode, RSA IQ block, SDR IQ). Sources not read are marked "unverified" in both files.

## Proposed steps

Each step: scope, depends on. Checks against device results (FSH, tinySA, LibreVNA-GUI) form the advanced-tier tests.

| Step | Scope | Depends on |
| --- | --- | --- |
| Q9a | Limit lines on traces: absolute and relative (to reference or marker), upper/lower, lin/log interpolation, pass/fail, margin, worst margin, a limit file (JSON, CSV), result in the `measure` header; UI line on the plot and a fail indicator; stop on fail | P6 (done); P6b markers for relative |
| Q9b | Transducer chain in layer 2: tables (antenna, cable, LISN, preamp) summed on a common grid, unit change dBµV to dBµV/m, applied to a raw trace, checked against the FSH's own transducer | Q9a (units), device_model Units rule |
| Q9c | Spectrum measurements from TR: channel power (+ density), ACLR, OBW (x %, x dB), CNR and C/N0, harmonics and THD, TOI, peak table; each checked against FSH, Siglent/Rigol or tinySA `measure` where the device has it | Q5 markers |
| Q9d | VNA formats and conversions beyond the plot: Z, Y, SWR, return loss, group delay with aperture, smoothing, limit lines and ripple limits on S-parameters | LibreVNA SCPI plugin (exists), Q9a |
| Q9e | EMI scan on peak: scan table (ranges, step, RBW, preview detector), standard limit lines (CISPR 32 A/B, CISPR 11, FCC 15), peak search with margin, suspect list, report (JSON, HTML) on traces the devices already deliver | Q9a, Q9b, Q9c (peak table), Q11 for export |
| Q9f | Zero-span measurements: burst power, rise/fall, duty cycle, AM depth, power versus time | Q3 |
| Q9g | EMI final measurement with QP, CISPR-AV, RMS-AV from IQ in the server (CISPR filters, charge/discharge/meter model), parallel channels from one IQ capture; checked against FSH K43 | Q10 (IQ stream), Q9e |
| Q9h | FSH receiver mode (K43) as the final-measurement source: dwell, QP and AV from the device; plus an FSH-vs-server comparison table | Q9e, Q7l (FSH modes) |
| Q9i | VNA time domain: low-pass/band-pass transform, windowing, gating, DTF and cable loss; checked against LibreVNA-GUI | Q4 (raw data) is not needed, only S; sweep with equal steps |
| Q9j | Port extension, de-embedding/embedding with Touchstone, auto extension | Q9i, Q8 |
| Q9k | Phase noise, FM deviation, frequency estimate from IQ, SEM and spurious search with a mask table | Q10, device multi-range sweeps |
| Q9l | LISN control plugin (phase switch), ambient subtraction as memory trace compare, overload flag per device | owner choice (hardware), Q6 |

Suggested first cut: Q9a, Q9b, Q9c, Q9d, then Q9e. Q9g only if the owner wants a QP result from SDR or RSA data.

## Questions for the owner

1. EMI depth: is a pre-compliance scan (peak preview, suspects, final values with the QP/AV of the FSH K43, or computed by us) enough, or must the server compute CISPR QP and RMS-average itself from IQ (Q9g: needs a pulse-generator calibration and still gives no compliance claim)?
2. Standards: which standard sets first (CISPR 32 class B and FCC 15 conducted and radiated, or CISPR 11/25 too)? We would encode limit tables from the standard text, which the owner must have or accept from memory (unverified in the research).
3. Final measurement in the device or in the server: should the server drive the FSH in receiver mode (K43, native QP, needs plugin control during a scan) as the reference, with the SDR/RSA path later as the cross-check?
4. External hardware: do you have or plan a LISN with remote phase switching, a pulse limiter, and an antenna with a factor file? If not, Q9l and the conducted-emissions flow are dropped; radiated and the transducer chain stay.
5. VNA scope: is the time domain (TDR/gating/DTF/de-embedding) wanted for the LibreVNA now, or after Q8 calibration, since the results depend on a calibrated S?
6. Limit and report files: our own JSON/CSV format, or must we import vendor files (R&S `.abslim`, `.rellim`, Keysight `.lim`/CSV, Touchstone) to work with existing project libraries?
