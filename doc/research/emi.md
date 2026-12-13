# EMI receivers and EMI options: survey (plan step Q9)

Documents only. Claims carry a source; anything not read in a manual or datasheet is marked "unverified". Searched 2026-12-13 with generic queries.
Device short names: **FSH** = R&S FSH20 (bench unit has K40, K42, K43, K15, K16, [audit/fsh.md](../audit/fsh.md)), **tSA** = tinySA Ultra,
**SDR** = LimeSDR / LibreSDR from IQ, **RSA** = Tektronix RSA507A. None of our devices is a CISPR 16-1-1 compliant receiver: the target is
pre-compliance, with the result checked against a device's own value where one exists (FSH QP, tinySA `calc quasi`).

## Sources

| Id | Document |
| --- | --- |
| ESR-DS | R&S ESR data sheet v06.00 <https://scdn.rohde-schwarz.com/ur/pws/dl_downloads/dl_common_library/dl_brochures_and_datasheets/pdf_1/ESR_dat-sw_en_3606-7201-22_v0600.pdf> |
| ESRP-DS | R&S ESRP data sheet <https://cdn-docs.av-iq.com/dataSheet/ESRP_Datasheet.pdf> |
| ESW-DS | R&S ESW data sheet v09.00 <https://assets-us-01.kc-usercontent.com/ecb176a6-5a2e-0000-8943-84491e5fc8d1/20be271d-fb9d-4407-bf96-a50df9c3445c/Rohde%20&%20Schwarz%20ESW%20EMI%20Test%20Receiver%20Specifications%20Data%20Sheet%20ver9.00.pdf>, product page <https://www.rohde-schwarz.com/us/products/test-and-measurement/emi-test-receivers/rs-esw-emi-test-receiver_63493-121280.html> |
| K54-DS | R&S FSW/FSV/FPL-K54 EMI application data sheet <https://www.farnell.com/datasheets/3541951.pdf>; FPL1-K54 option sheet <https://www.ttid.co.uk/sites/default/files/documents/RAS-Option_sheet__FPL1-K54_EMI_v1.01.pdf> |
| FSH-OM | R&S FSH operating manual <https://www.rftesolutions.com/pdf/analyzers/spectrum_analyzers/FSH4--Operating_Manual.pdf> (FW 3.10 copy: <https://www.trsrentelco.com/sites/default/files/resources-pdfs/Rohde_Schwarz_FSH6_Manual.pdf>); FSH data sheet v32 <https://storage.eleshop.eu/files/FSH_dat-sw_en_5214-0482-22_v3200.pdf> |
| N6141-MG | Keysight N6141A/W6141A EMI measurement application measurement guide <https://www.keysight.com/us/en/assets/9018-03396/user-manuals/9018-03396.pdf> |
| MXE-DS | Keysight N9038B MXE brochure 5990-7422 <https://www.keysight.com/us/en/assets/7018-02885/brochures/5990-7422.pdf>; release notes <https://www.keysight.com/bz/en/assets/9018-07140/release-notes/9018-07140.pdf> |
| RIG-EMI | Rigol DSA800 options and accessories (EMI-DSA800) <https://www.batronix.com/pdf/Rigol/UserGuide/DSA800_Options&Accessories_EN.pdf> |
| SIG-EMI | Siglent EMI-SSA3000X <https://www.siglenteu.com/accessory/emi-ssa3000x/> |
| EMCV | Tekbox EMCview <https://www.tekbox.com/product/emcview-pcsoftware-for-emcprecompliance-testing.html>, FAQ <https://www.tekbox.com/product/FAQ_EMCview.pdf> |
| SPIKE | Signal Hound, EMC pre-compliance with Spike <https://signalhound.com/wp-content/uploads/2023/06/TB-EMC-Precompliance-Concepts-with-RTSAs-Featuring-Spike-052421.pdf> |
| CISPR-RX | In Compliance, CISPR 16-1-1 requirements <https://incompliancemag.com/emi-measurement-receiver-requirements-cispr-16-1-1/>; Schwarzbeck <https://www.schwarzbeck.com/Datenblatt/EMIRcvrCISPR16.pdf>; Hudlicka slides <https://rfmw.cmi.gov.cz/documents/meetings/pulse/02_Meas_Receivers_QP_Det.pdf> |

ESL, FPH EMI options and ELEKTRA: the searches found no datasheet; those rows are "unverified" (R&S product pages are the place to check).

## 1. Who offers what

| Product | EMI functions | Source |
| --- | --- | --- |
| R&S ESR3/7/26 | receiver mode and analyzer mode; detectors max/min peak, RMS, average, QP, CISPR-average, RMS-average, up to 4 at once in receiver mode; stepped scan (measurement time 50 µs to 100 s per frequency) and time domain scan (step 0.25 x RBW); auto test sequence: preview, data reduction (peak list), final measurement | ESR-DS |
| R&S ESRP | ESR with preselection and preamp, 9 kHz to 7/26 GHz (unverified: details) | ESRP-DS |
| R&S ESW8/26/44 | FFT time domain scan standard (wideband extension to 970 MHz, so bands C and D in one capture); no preview needed (half the time); 21 preselection filters; K55 real-time spectrum; EMC32 for automation | ESW-DS |
| R&S ESL | EMI test receiver 9 kHz to 3/6 GHz, QP (unverified) | none read |
| R&S FSW/FSV/FPL + K54 | EMI bandwidths (200 Hz, 9 kHz, 120 kHz, 1 MHz; MIL 10 Hz, 100 Hz, 1 kHz), CISPR detectors, limit lines, correction factors, Auto Peak Search then automatic final measurement with QP and CISPR-AV into a results table. On FPL1000 EMI detectors cannot combine with min peak, auto peak or sample | K54-DS |
| R&S FSH | QP and average detectors with an option (K3 in old firmware, K43 in later manuals: which generation uses which is unconfirmed); with QP active the RBW is 200 Hz, 9 kHz, 120 kHz, 1 MHz at -6 dB, and selecting a 3 dB bandwidth turns QP off; absolute (.abslim) and relative (.rellim) limit lines made in FSH4View, checked after every sweep; transducers in dB, dBµV/m, dBµA/m; receiver mode K43: single frequency, frequency scan, EMI detectors, measurement time, transducers, limit lines | FSH-OM, [audit/fsh.md](../audit/fsh.md) |
| R&S FPH | EMI options: unverified (not in the K54 supported list; FSH and FPH are not listed there) | K54-DS |
| R&S EMC32, ELEKTRA | PC software: automated EMI tests, scan tables, reports. EMC32 is named in the ESW data sheet; ELEKTRA unverified | ESW-DS |
| Keysight N9038B MXE, N9048B PXE, N6141A/W6141A (N6141EM1E) | scan table of up to 10 ranges (RBW, step, points per RBW, attenuation, preamp per range); built-in limit-line library plus editor, limits import/export CSV and legacy .lim; limit test fills a signal list ("suspect list"), "delta to limit" column; separate pass/fail per limit line | N6141-MG, MXE-DS |
| Rigol DSA800 + EMI-DSA800 | QP detector, EMI filter 200 Hz, 9 kHz, 120 kHz (-6 dB); choosing QP forces the EMI filter | RIG-EMI |
| Siglent SSA3000X + EMI-SSA3000X | QP detector, RBW 200 Hz, 9 kHz, 120 kHz, 6 dB filter | SIG-EMI |
| Tekbox EMCview (PC) | drives Rigol and Siglent with the EMI option; two complete runs per graph (Average/QP, Peak/QP); peak scan first, then QP only on critical peaks (QP needs at least 1 s per point); CISPR project files, limit lines, correction files for cables, LISN, amplifiers, antennas; unlicensed: below 10 MHz only | EMCV |
| Signal Hound Spike | digital QP detector, EMC frequency scan displays for common standards, bar meters, spur table; free pre-compliance toolset | SPIKE |

## 2. CISPR 16-1-1 detectors and bandwidths

6 dB bandwidths and QP time constants (CISPR-RX; the three sources agree):

| Band | Range | RBW (-6 dB) | QP charge | QP discharge | QP meter |
| --- | --- | --- | --- | --- | --- |
| A | 9-150 kHz | 200 Hz | 45 ms | 500 ms | 160 ms |
| B | 0.15-30 MHz | 9 kHz | 1 ms | 160 ms | 160 ms |
| C, D | 30-1000 MHz | 120 kHz | 1 ms | 550 ms | 100 ms |
| E | 1-18 GHz | 1 MHz | peak (and average) only | | |

- Detector chain: IF filter, envelope detector, then peak (charge fast, hold), QP (charge/discharge/meter above, weights by pulse repetition rate), CISPR-average (envelope low-pass with the meter time constant, 160 ms bands A/B, 100 ms C/D; unverified), RMS-average (RMS and average weighted by a corner frequency per band, unverified: values not read).
- Measurement time per point: QP needs at least 1 s at a frequency to settle (EMCV FAQ; ESR-DS examples: a QP scan of 150 kHz-30 MHz at RBW 9 kHz with 1 s per point takes 2 s, and of 30-1000 MHz at 120 kHz with 1 s per point 80 s, which is far below points x 1 s, so the ESR does not dwell 1 s at every point (how it gets the time is unverified: probably preview-reduced or parallel evaluation)). Peak: 10 ms to 100 ms per point. Standard minimum dwell for stepped scans in CISPR 16-2-1: unverified.
- Step size: half the RBW or less (N6141 default two points per RBW, 4.5 kHz at 9 kHz, N6141-MG; ESR time-domain scan 0.25 x RBW, ESR-DS).
- Our existing layer 2: RBW and ENBW come from provenance (`spectrum.rbw`); the 6 dB EMI bandwidth is not the 3 dB RBW, so a plugin that offers EMI filters needs a distinct choice (device_model tag `spectrum.rbw_filter` was already floated, analyzer_features.md P5p-6).

## 3. Scan flow

| Item | Who | What |
| --- | --- | --- |
| Scan table | ESR, ESW, MXE/N6141, EMCview, FSH K43 | list of ranges: start, stop, step, RBW, detector(s), dwell, attenuation, preamp (per range on MXE: 10 ranges); one row per CISPR band is the default (A, B, C+D) |
| Preview scan | all except ESW time domain | fast peak (and average) scan of every range; Max-hold over several sweeps for intermittent emission |
| Peak search / data reduction | ESR, K54, N6141, EMCview | pick up to N peaks per range (or per sub-range) above a margin below the limit; acceptance: peak must exceed the "peak excursion"/delta-to-limit threshold, frequency clustering within a few RBW, optional manual add/delete |
| Final measurement | ESR, K54, N6141, EMCview, Spike | on each suspect: tune to the frequency, measure QP and CISPR-AV (RMS-AV) for the dwell (>= 1 s QP), list level, limit, margin (limit - level), pass/fail |
| Sub-ranges | ESR (and EMC32) | final measurement over a sub-range around each peak (maximize the level in +/- some RBW), not one frequency: unverified in detail |
| Margin and acceptance | MXE ("delta to limit"), ESR | report per suspect: level, limit, delta, verdict; overall verdict against a margin (for example 6 dB) |
| Time domain scan | ESR, ESW | FFT over wide segments, QP computed in parallel on every channel; ESW needs no preview |
| Parameters of the sequence | EMC32, K54 | per product: antenna polarisation, height, turntable angle, LISN phase: these steps need external hardware (below) |

## 4. Limit lines from standards

Items below are given for orientation, from memory: every value must be taken from the standard text before it is shipped (unverified).

| Standard | Scope | Example limit shape |
| --- | --- | --- |
| CISPR 32 / EN 55032 | multimedia equipment, class A and B | conducted class B QP 66 dBµV falling linearly with log f to 56 dBµV at 0.5 MHz, 56 to 5 MHz, 60 to 30 MHz; AV 56 falling to 46, 46, 50; class A QP 79 / 73, AV 66 / 60; radiated 30-230 MHz and 230-1000 MHz steps at 10 m |
| CISPR 11 | ISM, groups 1 and 2, class A/B | conducted and radiated, QP and AV |
| CISPR 14-1 | household appliances | conducted, disturbance power, QP and AV |
| CISPR 15 | lighting | conducted 9 kHz-30 MHz |
| CISPR 25 | automotive components | narrowband peak, QP, AV per class 1-5, in-vehicle antenna |
| FCC Part 15 | class A/B | 15.107 and 15.207 conducted as CISPR B; 15.109 radiated at 3 m: 40 dBµV/m 30-88, 43.5 88-216, 46 216-960, 54 above 960 MHz |

- Representation: a limit is a piecewise table (f, level) with a per-segment interpolation, plus a detector, a unit (dBµV, dBµV/m), a distance (radiated), and a class. Keysight and R&S keep it as lines per detector; N6141 imports .lim and CSV.
- Interpolation: linear in level against linear or logarithmic frequency; the conducted CISPR limits are log-linear (dB falls linearly with log f). Rigol and Siglent store absolute point lists only, with whatever interpolation the firmware applies (unverified). FSH: .abslim and .rellim files (FSH-OM).
- Distance conversion: radiated limits scale 20 dB per decade (3 m to 10 m = -10.46 dB, near field excepted): unverified here; Keysight and R&S offer the distance as a parameter in their limit library (unverified).

## 5. Correction chain: transducers

| Item | Who | Notes |
| --- | --- | --- |
| Transducer factor | FSH (two chained, primary any unit, secondary dB, spline interpolation, zero outside range; analyzer_features.md), MXE (corrections, summed in the "correction summary"), K54, Rigol and Siglent CSET tables, EMCview correction files | dB table versus frequency: antenna factor (dB(1/m)), cable loss, LISN factor (about 0 to 10 dB depending on the LISN), attenuator or pad, preamp gain (negative) |
| Chaining | all | total = sum of the enabled factors, on a common frequency grid (interpolate each, linear in dB versus log or linear f), applied to the reading, unit changes (dBµV to dBµV/m by an antenna factor) |
| Unit rule | | the unit of a trace changes with the correction (device_model.md Units); layer 2 can do the chain itself on a raw trace when the device offers none |

## 6. Hardware sides of EMI measurement

| Item | Notes |
| --- | --- |
| LISN phase control | ESH2-Z5 and ENV216 style LISNs switch line L1, L2, L3, N and PE by relay; ESR has a front panel connector (ESR-DS, unverified), ESRP, and R&S LISN options on FPL1-B5 (K54-DS). We would need a LISN-control plugin (serial or GPIO): unverified which interface. The scan repeats per phase and the report merges them |
| Pulse limiter and attenuator | in-line 10 dB limiter protects the input; its response is a correction factor |
| Overload detection | R&S shows an "OVLD" flag when the ADC or mixer overloads (ESR-DS, unverified wording); Keysight "IF overload", "ADC overload" (unverified); a final measurement with overload is invalid: the message is shown, attenuation is raised (or auto). For us: RSA flags overload in acquisition info (audit/rsa.md); SDR ADC clip counting from IQ; FSH reports "overload" status (unverified) |
| Ambient / background subtraction | commonly done by measuring the ambient first and flagging suspects within a few dB of it: EMCview and R&S EMC32 "ambient" trace (unverified); a plain approach: store the ambient as a memory trace (Q6) and report suspects above memory + margin, no energy subtraction |
| Preselector and preamp | ESW, ESRP; protects against broadband pulses, improves the dynamic range. None of our devices has an EMI-grade one; the RSA507A has none documented (unverified) |

## 7. Results and reports

- Result tables: marker/peak list with frequency, level per detector, limit, margin, correction, polarisation (R&S, Keysight); suspect list ordered by margin; "final result" table.
- Reports: EMC32 and Keysight generate PDF or HTML with the scan graph, limit lines, tables and configuration (unverified format); EMCview exports graphics and tables; Spike has a spur table. Our version: JSON of the scan plus a CSV and HTML report (Q11).
- IF analysis / real-time view beside the scan: R&S ESW offers K55 real-time spectrum and an IF analysis display (ESW-DS; unverified detail), ESR has IF-analysis and spectrogram displays (unverified), Keysight MXE offers real-time and spectrogram beside the scan (unverified), Spike shows spectrogram and bar meters. For us: the spectrogram (P5m) and the IQ views (Q10).

## 8. What our devices could do

| Function | FSH20 | tinySA Ultra | SDR (Lime, LibreSDR) from IQ | RSA507A |
| --- | --- | --- | --- | --- |
| Peak preview scan | yes (detector peak, existing plugin) | yes (`scanraw`, no detector choice) | yes, FFT of IQ | yes |
| QP, CISPR-AV (final measurement) | native with K43 receiver mode: check against our own computation | `calc quasi` (Ultra, unverified how it works over `scanraw`) | computed in the server from gap-free IQ | computed from the IQ block (up to 40 MHz, IQBLK, audit/rsa.md) |
| QP from zero-span samples (any device with zero span, Q3) | zero span at the CISPR RBW: the envelope is a sweep of N points over the sweep time; needs envelope sample rate above ~10 kHz (charge time constant 1 ms in bands B to D) for an exact QP: samples per second = points / sweep time: unverified for the FSH, feasible only for a longer dwell | zero span through `scanraw` (accepted, no time axis today); the sample rate is low: unverified | not needed | not applicable (use IQ) |
| Computing QP from IQ | | | steps: (1) channel filter: 6 dB BW 200 Hz / 9 kHz / 120 kHz / 1 MHz, a Gaussian-like filter matched to CISPR 16-1-1 selectivity (the standard gives a limit mask, not a filter; use a 4 or 5 pole synchronous design: accuracy limit unverified), (2) envelope = |z|, scaled to the pulse calibration, (3) charge/discharge/meter with time constants of §2, run at the envelope sample rate (after decimation to > 5 x BW), (4) maximum of the meter over the dwell, reported as dBµV. Gap-free capture of the whole dwell is needed (1 s: 61.44 MS/s x 4 B is 245 MB; decimate in the server in blocks) | the same, at 40 MHz capture |
| Parallel channels (ESW-style time domain scan) | no | no | yes: one capture of the full instantaneous bandwidth (up to about 56 MHz AD9363, about 61 MHz LimeSDR) gives every 120 kHz channel at once (FFT or polyphase), so one second covers the whole segment: scanning 30-1000 MHz takes about 18 captures | yes, 40 MHz segments |
| Limit lines, margins, peak list, suspect list | layer 2 on every trace | | | |
| Transducers | native two-factor chain, or layer 2 chain | layer 2 chain | layer 2 chain | layer 2 chain |
| Overload detection | device status (unverified) | none | ADC saturation count from IQ | RSA acquisition flags |
| Absolute accuracy | good (factory-calibrated, preselection by filters unverified) | about +/- 1.5 dB, poor dynamic range | uncalibrated: needs a per-unit calibration and an external reference; no preselection; images and LO leakage | +/- 1 dB class (unverified), no preselector |
| Verdict | most useful: QP checked against device K43 | peak only in practice | pre-compliance quality at best; useful as a cheap scan | strongest IQ source for QP in the server |

Accuracy limits that apply everywhere:
- The CISPR pulse response requirement (receiver calibrated with a CISPR 16-1-1 pulse generator at repetition rates 1 Hz to 100 Hz and more) cannot be met without a test: a calibration step with a pulse generator should be a documented procedure, not a claim.
- No preselection: broadband pulses overload the ADC (unverified for each device); the verdict then uses an attenuator and the overload flag.
- The comparison against the FSH K43 is the natural advanced-tier test: same CW or pulse source, QP and AV within about 1 dB.

## 9. Design hints for layer 2

- Keep the scan as server state: scan table (rows), per-row detector set, dwell, correction chain, limit set, state (preview, search, final), and results (suspect list). Controlled by the same token as the device; the server tunes the device itself (needs plugin writes during a sweep, bench rules).
- Final measurement needs the device to dwell at a frequency: FSH (zero-span or receiver mode), RSA (IQ block), SDR (IQ): a "dwell" call in the stream API is a new capability.
- Reports and results are plain data (JSON) first; the UI shows them in a table and the plot has limit lines and a marker for every suspect.
