# Analyzer and VNA measurements and limit features: survey

Documents only. "Ours" = what layer 2 can compute from frames ([measurement.md](../measurement.md)). Algorithms are the textbook ones; the
manuals name the settings. Every claim not read in a manual is "unverified". Existing survey of the SCPI side: [analyzer_features.md](../analyzer_features.md) §7, §8.

Frame inputs: **TR** = trace in the frame's unit with RBW (ENBW, detector from provenance), **IQ** = complex samples with sample rate and center, **S** = complex S-parameters
over frequency, **ZS** = zero span (level versus time). Device columns: who computes the result itself, so we can cross-check: FSH (K40 and options), tSA (tinySA `measure`),
LVNA (LibreVNA-GUI), FF (FieldFox).

## Sources

| Id | Document |
| --- | --- |
| FSW-UM | R&S FSW user manual (channel power and ACLR 6.2, OBW 6.4, SEM 6.6) <https://cores.research.asu.edu/sites/default/files/2025-02/FSW_UserManual.pdf>, older copy <https://www.atecorp.com/getmedia/0024528c-e4dd-455d-a45b-71b005a131e0/rohde-schwarz-fsw_manual_1.pdf>; phase noise is the FSW-K40 manual (not read) |
| FSH-OM | R&S FSH operating manual <https://www.rftesolutions.com/pdf/analyzers/spectrum_analyzers/FSH4--Operating_Manual.pdf> |
| ZNB-UM | R&S ZNB user manual (Trace Config: Time Domain, Time Gate, Limit Test, Ripple Test; de-/embedding) <https://www.manualslib.com/manual/2623826/RAnds-Znb-Series.html>; ZNL <https://allice.de/wp-content/uploads/2019/07/Rohde-Schwarz-ZNL-ZNLE-Manual-web.pdf>; ZND (delay aperture, ripple file `.ripple`) <http://damoatool02.cafe24.com/pdf/RnS/ZND_UserManual_en_59.pdf> |
| FF-DS | Keysight FieldFox technical overview 5992-3703 <https://www.keysight.com.cn/content/dam/keysight/en/doc/ungate/technical-overviews/5992-3703.pdf>; product page <https://www.keysight.com/us/en/product/N9918BU/fieldfox-handheld-software-n9918b.html> |
| LVNA-UM | LibreVNA user manual <https://selteq.com.ua/wp-content/uploads/2023/08/librevna-user-manual.pdf> |
| NVS | NanoVNA-Saver <https://github.com/NanoVNA-Saver/nanovna-saver>, TDR fork <https://github.com/arrlee/nanovna-saver-TDR> |
| Keysight X-series, ENA, Anritsu, Siglent measurement manuals | not opened in this pass: all rows citing them are "unverified"; the SCPI names for Siglent/Rigol/FieldFox are in analyzer_features.md §7 with their sources |

## A. Spectrum analyzer measurements

| Measure | Algorithm | Needs | Our devices | Device computes (cross-check) |
| --- | --- | --- | --- | --- |
| Limit lines (upper/lower, absolute) | per trace point: interpolate the line at x (lin or log f), compare in dB (or in the unit of the line); fail if above upper or below lower; list the points; keep a margin = line - level, worst margin | TR | all | FSH (`CALC:LIM`, `.abslim`), Siglent, Rigol (`:CALC:LLINe`), FF: fail flag |
| Relative limit lines | the line is offset from a reference level (the ref. level or a marker, which moves it) and a reference frequency | TR | all | FSH `.rellim`; R&S "relative to reference level" (FSH-OM) |
| Margin, beep, stop on fail | margin: shift the line by a delta before comparing (fail at line - margin); beep and stop-on-fail are UI/server actions: browser audio and a hold of the sweep; R&S/Keysight offer "sweep stop on fail" (unverified) | TR, sweep control | all | FSH shows a limit-check message (FSH-OM) |
| Channel power | integrate power over the channel: P = sum 10^(L/10) over points in [f0 - BW/2, f0 + BW/2] x (RBW-normalisation: bin width / RBW / ENBW); trace in dBm with RBW required; log average biases (2.51 dB, measurement.md C); use the RMS or power average | TR with RBW and detector | all; accurate with RBW much smaller than the channel (R&S: RBW about 1-3 % of the channel, FSW-UM, unverified exact) | FSH `CALC:MARK:FUNC:POW` (analyzer_features.md §7), Siglent `:MEASure:CHPower?`, Rigol `:FETCh:CHPower?`, FF; tSA `measure channelpower` (unverified name) |
| Channel power density | P / BW in dBm/Hz | same | | Siglent/Rigol `:CHPower:DENSity?` |
| ACLR / ACPR | channel power of the main channel and of adjacent and alternate channels at an offset and bandwidth; ratio in dBc; optional filter weighting (RRC) over the points before the sum: a weighting by frequency, applies to the sum only | TR | all (weighting needs a filter table) | FSH `POWer:ACHannel`, Siglent `:MEASure:ACPRatio`, Rigol `:FETCh:ACPower`, FF |
| OBW (99 %) | cumulative power from the low and the high end until each holds (1 - p)/2 of the total over a span; OBW = f_hi - f_lo; also the center and the frequency error | TR | all | FSH (`OBAN`), Siglent `:MEASure:OBWidth?`, Rigol `:FETCh:OBWidth?`, FF `:SENSe:OBW:PPOW`, tSA `measure obw` (unverified) |
| x dB bandwidth | N dB down from the peak, interpolating both sides (already in measurement.md as the marker function) | TR | all | R&S marker function; Rigol `EBWidth` |
| SEM | a mask of (offset range, RBW, absolute and relative limits) from a standard or file; one trace segment per range measured at that range's RBW (a list sweep), compare the peak per range to the mask | TR per range, so a multi-range sweep of different RBW | needs a device that can sweep ranges with different RBW: FSH (`SWE:MODE ESPectrum`), a server-driven sequence on others | FSH K40 mask files, FF `:SENSe:SEMask`, FSW (FSW-UM 6.6) |
| TOI / IP3 | two tones f1, f2: measure P1, P2, and the IM3 products at 2f1 - f2 and 2f2 - f1 (frequency search near the expected points); TOI = P + (P - P_IM3) / 2 per side, mean | TR | all, with two-tone generator | Siglent `:MEASure:TOI?`, Rigol `:FETCh:TOIntercept?`; tSA `measure oip3` |
| Harmonics, THD | find the fundamental (peak), search +/- RBW at n x f0 for n = 2..N; harmonic level dBc; THD = sqrt(sum 10^(Lh/10)) / fundamental | TR over a wide span (or several narrower spans around each harmonic) | all (span limits) | FSH `CALC:MARK:FUNC:HARM`, Rigol `:FETCh:HARMonics`, Siglent `:SENSe:HARMonics`; tSA `measure harmonic`, `thd` |
| Spurious search | sweep ranges with a limit; list every peak above the limit (excursion rule): ties into the EMI suspect list | TR | all | R&S Spurious Emissions (FSW-UM, listed), FSH `SWE:MODE LIST` |
| Noise marker / noise density | N = P - 10 log10(RBW x ENBW) + C (done in measurement.md, with the detector rules) | TR | done | FSH, Rigol/Siglent noise marker (analyzer_features.md) |
| Phase noise | marker: offset f, level relative to the carrier minus 10 log10(RBW x ENBW) + C in dBc/Hz; full measurement: a log-spaced offset sweep with RBW tied to the offset (typically 10 % of the offset) and averaging; correction C as above. Residual: analyzer LO noise limits it | TR, narrow RBW | RSA, FSH good; tSA and SDRs poor (own LO noise dominates): report a "floor" line | FSH `PNOise` (unverified), FSW-K40 (not read), tSA `measure phasenoise` |
| CNR, C/N0 | C: channel power of carrier; N: noise density in the noise band; C/N = C - N - 10 log10(BW) in the carrier BW; C/N0 = C - N density | TR | all | Siglent `:MEASure:CNRatio?`, Rigol `:FETCh:CNRatio?`; tSA `snr` |
| AM modulation depth | from the carrier c and the two sidebands s1, s2 in the spectrum: m = 2 x 10^((Ls - Lc)/20) with Ls the mean sideband level and Lc the carrier level, both in dB; or from zero span: m = (Vmax - Vmin) / (Vmax + Vmin) of the envelope | TR (spectrum) or ZS (time) | spectrum all; ZS needs zero span | tSA `measure am` (unverified), FF/Keysight analog demod (unverified) |
| FM deviation | from the spectrum: Bessel null method (unverified practical use); or from IQ phase difference: f_inst = d(arg z)/dt / 2 pi, deviation = (max - min)/2 | IQ | SDR, RSA | tSA `measure fm` (unverified) |
| Frequency counter | count to a resolution of 1 Hz: not from a trace (limited by point spacing and RBW); the marker counter does a short zero-span phase-locked count in the device. Layer 2 can estimate from IQ with an FFT peak plus parabolic interpolation, 1/100th of a bin | device value or IQ | device's own; IQ estimate for SDR/RSA | FSH counter marker (`CALC:MARK:COUN`, unverified), Siglent/Rigol, FF |
| Power versus time, burst (zero span) | in zero span: samples of level at the RBW; burst power = average over the on-period; on/off threshold (level above x dB of the peak), rise/fall time (10-90 %), duty cycle, period, pulse repetition | ZS | FSH, tSA, RSA/SDR from IQ | R&S "Power vs time" (unverified), FF, FSH time-domain power (unverified) |
| Gate | a gate delay and length in time selects the part of a signal; gated sweep needs a device (a gated detector in hardware) | device | FSH gated sweep (K? unverified), RSA from IQ by choosing samples | FF option 238 gated FFT (FF-DS) |
| Peak table / peak list | sort local maxima above a threshold and with a peak excursion: Keysight "peak table", R&S "marker peak list" with number of peaks, sort by level or by frequency, threshold, optional limit-fail only | TR | all | R&S, Keysight (unverified details) |
| Trace math | A - B, A + B, A - B + ref, memory trace math | TR | all | Rigol/Siglent/Keysight (unverified details) |
| TX power, emission bandwidth | see analyzer_features.md §7 | TR | all | |

## B. VNA measurements

| Measure | Algorithm | Needs | Our devices | Device computes |
| --- | --- | --- | --- | --- |
| Formats and conversions | log mag 20 log10|S|, phase arg(S) (unwrapped option), linear mag, real, imag, SWR = (1 + |G|)/(1 - |G|), return loss -20 log10|G|, Smith, polar; Z = Z0 (1 + G)/(1 - G); Y = 1/Z; Z and Y for two-port series/shunt: Z = 2 Z0 (1 - S21)/S21 (series-thru) and Y = 2 (1 - S21)/(Z0 S21) (shunt-thru): textbook, unverified for each vendor | S | LibreVNA, FSH VNA | LibreVNA-GUI traces and formats; ZNB formats |
| Group delay and aperture | tau = -d(phase)/d(omega) by finite difference over an aperture of N points or a frequency span: wider aperture smooths the noise, loses resolution; delay aperture is set in ZNB Trace Config > Format (ZNB-UM, ZND copy) | S (unwrapped phase) | LibreVNA | ZNB, FF |
| Smoothing | moving average of dB or complex points over an aperture | S | | ZNB (unverified) |
| Time domain transform (TDR/TDT) | inverse Fourier of the (windowed) S over frequency: low-pass mode needs harmonic grid from DC (extrapolate DC, mirror to negative frequencies, real result, step and impulse response: step = cumulative sum of impulse); band-pass mode: complex impulse, no DC, resolution c/(2 BW), window: rectangular, Hamming, Hann, Kaiser (beta), Chebyshev (names per vendor; unverified); alias range = (N - 1)/(span); distance = t x velocity factor x c / 2 (reflection) | S (S11 or S21), with a frequency grid of equal steps | LibreVNA; 0.3 MHz-6 GHz span gives sub-ns resolution | LibreVNA-GUI TDR with low-pass/band-pass (LVNA-UM), ZNB-K2 (ZNB-UM), FF option 010/215 (FF-DS), NanoVNA-Saver TDR (NVS) |
| Time gating | window (rect, a Kaiser-like edge shape) in the time domain on the transformed data, back transform to frequency: gate start, stop, center, span; band-pass or notch (block) gate | S, equal steps | LibreVNA | LibreVNA-GUI gate (LVNA-UM), ZNB Time Gate tab, FF option 010 |
| Port extension | shift the reference plane: S11' = S11 x exp(+j 2 w t_ext) x exp(2 alpha l) (the phase reference moves back toward the DUT by the delay t_ext, the loss is removed twice); S21 with the sum of both ports; t_ext in s or length with a velocity factor; auto-extension from an open or a short | S | all | LibreVNA-GUI Tools > De-embedding (LVNA-UM), NanoVNA-Saver port extension (NVS), ZNB offset |
| De-embedding / embedding | convert S to T (cascade matrices), multiply by the inverse (de-embed) or the matrix (embed) of a 2-port (from a Touchstone file or a model: series R/L/C, shunt, transmission line); ZNB does it on wave quantities "in one multiplication" (ZNB-UM); two-thru and 2x-thru methods as helper algorithms (LVNA-UM) | S, Touchstone | LibreVNA | LibreVNA-GUI, ZNB |
| Cable loss and DTF | cable loss: 1-port from S11 of a short or open at the far end: loss = -(return loss)/2 per length; DTF: TDR-like transform of S11 shown in distance, with a window and a velocity factor, markers at the faults | S11 | LibreVNA, FSH (VNA mode, cable and antenna K? unverified) | FF CAT (DTF, RL, 1-port cable loss, option 215 TDR; FF-DS), FSH cable and antenna mode |
| Limit lines on S-parameters | the same as the analyzer limit: per trace, per format (dB, phase, delay), upper/lower, points as segments (lin or log f), fail flags per trace and overall; show margin | S (computed in the format) | all | ZNB Limit Test tab; FSH, FF, LibreVNA-GUI (unverified) |
| Ripple limits | per band (f1-f2), the peak-to-peak variation of the trace in the band must stay below a value; the ripple line is a band table (`.ripple`) | S | all | ZNB Ripple Test tab (ZNB-UM, ZND copy) |
| Averaging, IFBW | averaging in the complex domain across sweeps (VNA), IFBW device | S | | |
| Impedance matching and stability: |S11|, K factor | K = (1 - |S11|^2 - |S22|^2 + |D|^2)/(2|S12 S21|), mu | S two-port | LibreVNA with two ports | ZNB (unverified) |

## C. Inputs we need that the plugins may not give yet

| Need | Used by | State |
| --- | --- | --- |
| Zero span in every plugin | burst, AM, power-vs-time, QP from samples | FSH, tSA (`scanraw`), sim, the SDRs from IQ, the RSA in zero span, LibreVNA in analyzer mode |
| IQ blocks with center, sample rate | FM, frequency estimate, EMI QP, gating | RSA (IQBLK), SDR (Soapy) |
| Equal frequency steps from DC-ish for TDR low-pass | VNA TDR | LibreVNA's sweep is linear by default; `sweep.spacing` offers `log`, which is not equal steps; a start of 0 is not possible, so low-pass uses extrapolation of the first point |
| Raw uncorrected S (for the server calibration) | de-embedding | exists — the LibreVNA delivers uncalibrated S, the frame says `uncalibrated`; the server's calibration that uses it is open |
| Two-tone generator control | TOI | tSA generator, LibreVNA second port |
| RBW, ENBW and detector in provenance | channel power, OBW, noise, phase noise | exists (measurement.md) |
