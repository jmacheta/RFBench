# Completeness audit (plan step Q7)

Goal (owner, 2026-12-13): the web UI replaces the devices' front panels; every option a supported device offers through its API or hardware should be
implemented, or consciously left out. One file per device lists, per area, what the device or API offers (with its source), what our plugin has, the gap and a
suggested step. Documents only: no code changed, no device touched. Sources are cited in each file; claims not checked against a manual or a source are marked
"unverified".

| File | Device |
| --- | --- |
| [tinysa.md](tinysa.md) | tinySA Ultra / Basic |
| [librevna.md](librevna.md) | LibreVNA: VNA, spectrum analyzer, generator, device protocol |
| [limesdr.md](limesdr.md) | LimeSDR-USB (SoapyLMS7) |
| [libresdr.md](libresdr.md) | LibreSDR / PlutoSDR AD9363 (SoapyPlutoSDR, libiio) |
| [rsa.md](rsa.md) | Tektronix RSA507A (RSA API 1.0.0014 header) |
| [fsh.md](fsh.md) | R&S FSH20 (reuses [analyzer_features.md](../analyzer_features.md)) |

## Summary: device by area

C = complete (everything the device offers that a panel exposes is in the schema), P = partial, M = missing, - = the device has none. Markers, trace
math, memory traces and zero span are layer 2 or server work (Q3, Q5, Q6) and are not counted as plugin gaps. Calibration is Q8, measurements Q9, IQ views Q10,
export Q11.

| Area | tinySA | LibreVNA | LimeSDR | LibreSDR | RSA507A | FSH20 |
| --- | --- | --- | --- | --- | --- | --- |
| Frequency, span, points | C | C | C | C | C | C |
| Amplitude (level, attenuation, preamp, units) | C (ext gain, lna2, agc in Q7a) | - | P (no absolute level) | P (AGC, RSSI) | P (no unit selection) | C |
| Bandwidth (RBW, VBW, filters) | C | C (VNA IFBW, SA RBW) | P (derived only) | P (derived only) | P (no VBW) | C |
| Sweep, trigger | P (trigger in Q7a, zero span only: the span `scanraw` ignores it) | C (log/power sweep, dwell, acquisition limit in Q7d/Q7e; trigger/sync: the separate step, librevna.md §7) | C | C | P (trigger params in Q7h, unverified) | C (trigger level in Q7k) |
| Traces, detectors | C (calc modes in Q7a; no detector choice) | C (trace 2 in Q7d/Q7e) | C | C | P (traces 2-3) | C |
| Markers and native measurements | M (`measure`, `marker`) | M (GUI-level: Q5/Q9) | - | - | M | P (counter, noise, N dB in Q7k; native measurements Q9) |
| Modes | P (high input not offered: the bench firmware rejects it) | C (3 modes) | P (RX only) | P (RX only) | P (analyzer only) | P (analyzer only) |
| Generator, tracking generator | P (modulation, sweep) | C | M (TX forbidden) | M (TX forbidden) | C (CW only) | M (P7b) |
| I/O and reference | M (cal output) | C (reference in/out in Q7d/Q7e) | M (clock source) | M (XO, ext clock) | P (source at open only) | C |
| Calibration | - | P (amplitude tables read-only in Q7e; error correction Q8) | P (skipCal, no DC/IQ) | P (no tracking control) | P (alignment read-only) | M (P7b/Q8) |
| Status, system | C | C (temperatures, frequency correction read in Q7d/Q7e) | M (sensors) | M (sensors) | P (no power, flags) | C |
| Files, presets | M (presets) | M (GUI files) | M (config files) | - | - | - (MMEM forbidden) |

## Most valuable gaps, ranked

Ranking = value for a user who wants to drop the front panel, then cost.

1. FSH network analyzer mode and tracking generator (P7b): the largest missing instrument function on the best bench device; also the base of the FSH calibration (Q8). FS §4 rows, AF §10.
2. LibreVNA log and power sweeps, dwell time, reference in/out, tracking-generator normalisation, signal ID, PORT2 trace (librevna.md; all are SCPI commands the GUI already offers, so cheap).
3. Trigger on tinySA, RSA (and the FSH trigger level): needed for zero span and burst signals (tinysa.md, rsa.md, fsh.md). [x] the tinySA and the RSA triggers delivered by Q7a and Q7h (2026-12-14; the RSA unverified, not attached); the FSH trigger level delivered by Q7k (a percentage of the reference level, fsh.md §3 M19).
4. Device marker/measurement results: tinySA `measure` family (harmonics, OIP3, phase noise, SNR, OBW, AM/FM, THD, channel power, noise figure), FSH channel power, ACLR, OBW, harmonics, SEM - each checked against our layer-2 value as the plan demands (Q9 with Q7c and Q7k).
5. SDR receive quality controls: DC offset and IQ correction, explicit calibration, AGC mode, XO correction, clock source, user bandwidth and sample rate (limesdr.md, libresdr.md): without them the DC spike and image spur stay.
6. RSA traces 2-3, VBW, vertical unit (rsa.md): cheap, API calls already named in the seam. [the trigger half was delivered by Q7h, unverified — the RSA is not attached.]
7. RSA DPX spectrum and spectrogram: the RSA's main reason to exist (real-time bandwidth); needs a new stream kind (rsa.md).
8. tinySA generator: AM/FM/burst modulation, generator sweep, high output, calibration output (tinysa.md; output never on at the bench: tests are scripted).
9. RSA reference source, GNSS position and time, power and battery status, alignment action, acquisition flags (overload, ref unlock) (rsa.md).
10. Device status everywhere: LibreVNA temperatures, SDR chip temperature and lock flags, RSA flags: read-only, cheap, no safety questions.
11. LibreVNA native-driver extras (Q4): amplitude calibration tables (source and receiver), standby sweep with `InitiateSweep`, trigger and multi-device sync, fixed power and DFT flags.
12. SDR transmit (generator, tracking generator): today forbidden by the receive-only rule; an owner decision (limesdr.md, libresdr.md).
13. tinySA trace calc modes and presets (`calc`, `save`/`recall`): the effect on `scanraw` output is unverified; layer 2 covers max/min/average. [x] the calc modes delivered by Q7a (`trace[1].mode`) and the effect measured: none on `scanraw` (tinysa.md §2); presets: not now (owner).
14. FSH other modes: interference analyzer (K15/K16), cable and antenna and DTF (fsh.md); receiver mode is in Q9.
15. FSH minor settings: span full/step/offset, reference position, Y scale log/lin, channel tables (fsh.md). [x] delivered by Q7k (2026-12-14): offset, center step, reference position, Y scale and the trigger level; span full is an event with no state, the autoscale and span-previous stay UI helpers, channel tables not now (owner).

## Proposed steps

Ids continue the plan's Q numbering. Each step names the device and scope; the plugins give full control; only their tests keep the bench rules (hardware_bench.md).

- Q7a: tinySA analyzer controls: `trigger` (mode, level, external), `ext_gain`, `lna2`, `agc`, `spur avoid`, `ultra`, the `calc` trace modes (check on the bench first), high input mode, presets as owner decides; schema, tests, recordings. [x] 2026-12-14, delivered (tinysa.md §2 Q7a table, §4 rows): `trigger.mode`/`trigger.level` (the trigger gates the zero-span scan and `acquire` reports `waiting for trigger`; the span `scanraw` ignores the trigger — bench evidence), `ext_gain`, `lna2`, `agc`, `avoid` (the audit's "spur avoid"), `ultra`, `trace[1].mode` (the device's `calc`); `trigger external` and the high input are **not offered** — the bench firmware rejects both (evidence in tinysa.md §2); presets: not now (owner).
- Q7b: tinySA generator: `modulation` (AM, NFM, WFM, Ultra FM/burst), generator sweep, `levelchange`, high output, calibration output; scripted tests only.
- Q7c: tinySA `measure` family and `channel`: results as read-only values; advanced test against layer 2.
- Q7d: LibreVNA via the SCPI plugin (before or after Q4): log and power sweep, dwell time, reference in/out, temperatures, SA PORT2 trace, signal ID, tracking-generator normalisation. [~] merged with Q7e into one native-driver step per the owner's decision of 2026-12-13 (Q4 removed the SCPI path): design fixed in librevna.md §2c–§2e, §4, §7; the rows closed in audit/librevna.md; the tracking-generator normalisation is Q6's data − memory (documented, nothing added); delivery pending the code and the bench run.
- Q7e: LibreVNA native driver extras (needs Q4): amplitude calibration tables and ASC/ARC flags, standby sweep, trigger/sync, DFT and fixed-power flags, frequency correction read. [~] merged with Q7d (above): the tables are read-only (the writes stay never-send), the standby sweep is adopted only if the bench shows lower latency, trigger/sync and the compound device go to the separate step that needs two units (librevna.md §7); delivery pending the code and the bench run.
- Q7f: SDR receive controls through the Soapy seam (and libiio for the Pluto): DC and IQ correction, calibrate action (owner decides skipCal), AGC mode, user bandwidth, sample rate, oversampling, GFIR, clock source and XO, RSSI, temperature and lock sensors. [x] 2026-12-14, delivered (soapy.md §2a, §2b, §3b step 4, §4, §6f, §7; limesdr.md and libresdr.md "Q7f outcome"); the code, the bench run and one review round are done in this step: `rf.sample_rate`/`rf.bandwidth` with `.auto` flags (the derivation stays the default; a fixed rate coerces the span to one capture and ends the stepped sweep), `rf.oversampling`/`rf.gfir`/`rf.dc_offset_mode`/`rf.dc_offset.re/.im`/`rf.iq_balance.re/.im`/`rf.iq_tracking`/`agc.mode`/`clock.source`/`clock.reference_rate`/`clock.master_rate`/`rf.freq_correction`/`rf.rssi` and the `status.*` sensors, the `calibrate_rx` action (Lime `CALIBRATE_RX`, internal loopback, **unverified on the bench**; streams keep `skipCal`); the libiio rows travel through the plugin's own context over `ip:` only — over USB libiio resets the device's pipes when a context is created, so they are absent there, not faked (§6f). The bench (2026-12-14, §7) found the LibreSDR's firmware does not carry the DC/IQ tracking attributes, so `rf.dc_offset_mode` and `rf.iq_tracking` are absent on it on both transports; `rf.rssi` is the `rssi` of `ad9361-phy` `voltage0`; `rf.freq_correction` (`xo_correction`) is not in ppm and refuses writes outside a narrow window around its read value. Open: the Pluto `calib_mode` (attribute unverified), the absolute-level calibration table (owner decides).
- Q7g: SDR transmit: a CW and modulated generator with full control; tests transmit only under a cabled setup name.
- Q7h: RSA analyzer settings: trigger, VBW, traces 2-3 with detectors, vertical unit, read-only generator frequency. [~] the trigger half delivered 2026-12-14 (rsa.md §4 rows, marked unverified — the RSA is not attached): the `TRIG_*` API mapped onto the shared `spectrum.trigger` ids (mode, source, slope, level, position); `TRIG_SetTriggerTime` and `TRIG_ForceTrigger` are not offered (no shared id). VBW, traces 2-3, the vertical unit and the read-only generator frequency stay.
- Q7i: RSA system: reference source, external reference, GNSS enable, position and time, power status, acquisition flags, event status, alignment action behind confirmation.
- Q7j: RSA DPX spectrum and spectrogram stream (with Q10 for IQ block and stream).
- Q7k: FSH minor settings: span full/auto/step, frequency offset, reference position, Y scale, trigger level, channel tables; device marker results (counter, noise, N dB). [x] 2026-12-14, delivered (fsh.md §2–§5, device model §5 "Device marker results", measurement.md): `freq.offset` (shapes the data, shifts the measurement window), `sweep.center_step`, `display.ref_position`, `display.scale` and `trigger.level` (the shared id; a percentage of the reference level, 0–100 — the bench unit takes it in every span and acts under the zero-span `VID` source, fsh.md §3 M19) are settings query fields 23–27; `FREQ:SPAN:FULL` is an event with no state and the autoscale/span-previous are UI helpers, out by the owner's decision; channel tables: not now (owner). The device marker results are three actions (`frequency_counter`, `noise_marker`, `ndb_down`), each running one synchronised sweep at marker 1 and restoring the marker and the function; the layer-2 noise comparison is the advanced test — written, not run on the bench yet, the hardware having gone away on the 2026-12-14 evening — whose 2026-12-14 bench probe measured −1.60 ± 1.49 dB sample and +0.51 ± 0.55 dB RMS (measurement.md: the 2.51 dB correction stands). The counter-vs-signal comparison is not runnable on this bench: the tracking generator is undefined in `SAN` (−113, fsh.md §3 M28), so the counter test checks protocol and no-value answers only.
- Q7l: FSH modes: cable and antenna (DTF), interference analyzer tools, scan lists (list mode, SEM); network analyzer stays P7b.

Cross references: Q3 zero span, Q5 markers, Q6 memory traces and math, Q8 calibration, Q9 measurements and EMI, Q10 IQ, Q11 export.
