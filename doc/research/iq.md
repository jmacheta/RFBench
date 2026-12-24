# IQ mode, real-time analysis and recording: survey (plan step Q10)

Documents only. Claims carry a source; anything not read in a source is marked "unverified". Searched 2026-12-17/18.
Device short names: **SDR** = LimeSDR / LibreSDR (IQ from the SoapySDR plugin), **RSA** = Tektronix RSA507A (detached;
`iq` mode implemented, DPX probed only), **tSA** = tinySA Ultra, **FSH** = R&S FSH20, **sim** = the simulator plugin.
Owner decisions this survey serves (2026-12-14/17): every computation is in the server, the browser draws what it gets;
one design for the spectrogram and the persistence views on every IQ-capable device (the RSA's native DPX where it
exists, computed from IQ in the server for the SDRs; the existing waterfall P5m is the starting point); tag-driven UI,
no device-specific UI code; Q9k comes after Q10 and Q9g is in the backlog; no new hardware on the bench.

## Sources

| Id | Document |
| --- | --- |
| SV-PM | SignalVu-PC Programmer Manual 077072115 (10 June 2021), mirror <https://res.cloudinary.com/iwh/image/upload/q_auto,g_center/assets/1/26/SignalVu-PC-Programmer-Manual-077072115-10June2021.pdf> |
| SV-FAQ | SignalVu-PC FAQ 37W-60373-0 <https://w140.com/tekwiki/images/8/8b/37W-60373-0.pdf> |
| SV54-DS | Tektronix SV54NL-SVPC (analog modulation option) data sheet <https://assets.testequity.com/te1/Documents/pdf/tektronix/SV54NL-SVPC-Datasheet.pdf> (read as a search snippet) |
| TEK-BLOG | Tektronix blog "RF capture and playback" <https://www.tek.com/en/blog/rf-capture-and-playback> (read as a search snippet) |
| DPX-P | Tektronix DPX primer 37W-19638-6 <https://download.tek.com/document/37W_19638_6_HR.pdf> |
| RSA-PR | Tektronix RSA300-500-600 API Programming Reference 077103104 <https://download.tek.com/manual/RSA300-500-600-Series-Spectrum-Analyzers-API-Programming-Reference-077103104.pdf> |
| RSA5A-DS | RSA500A series data sheet Feb 2022 <https://assets-us-01.kc-usercontent.com/ecb176a6-5a2e-0000-8943-84491e5fc8d1/3d56907d-c65d-4c4d-872f-0e66a5687228/Tektronix%20Spectrum%20Analyzer%20RSA500A%20Series%20Portable%20Spectrum%20Analyzer%20Data%20Sheet%20ver%20Feb22.pdf> |
| RSA3B-DS | RSA306B data sheet <https://www.trsrentelco.com/sites/default/files/resources-pdfs/Tektronix_RSA306B_Spec_Sheet.pdf>; another copy <https://assets.testequity.com/te1/Documents/pdf/RSA306B-ds.pdf> (the SV56 Playback text) |
| RSA7K-DS | RSA7100A data sheet <https://rituchina.com/upload/profile/20231019/RSA7100A-Datasheet.pdf> |
| FSW-UM | R&S FSW User Manual 1173.9411.02 v58 — local text `~/Dokumenty/strata/research-scratch/FSW_UserManual.txt`; PDF <https://cores.research.asu.edu/sites/default/files/2025-02/FSW_UserManual.pdf> |
| FSW-RT | R&S FSW Real-Time Spectrum Application and MSRT Operating Mode User Manual 1175.6484.02 v23 — mirror <https://manualmachine.com/rohdeschwarz/fsw8/26563688-user-manual/> (pages 10–100 readable; §9.2–9.4 and ch. 10 are not in the mirror: unverified) |
| FSW-IQA | R&S FSW I/Q Analyzer and I/Q Input User Manual 1175.6449.02 v16 <http://www.av.it.pt/medidas/Data/Manuais%20&%20Tutoriais/65%20-%20SMW200A/FSW_2.00_05_2014/documents/Manuals/UserManual/FSW_IQAnalyzer_UserManual_en_16.pdf>; product page <https://www.rohde-schwarz.com/us/manual/fsw-i-q-analyzer-user-manual_78701-29040.html> |
| K70-DS | R&S FSW-K70 data sheet PD 3606.6957.22 v02.00 <http://www.av.it.pt/Medidas/Data/Manuais%20&%20Tutoriais/69%20-%20FSW8/User%20Documentation/documents/Product_Information/FSW_K70_Datasheet.pdf> |
| K70-UM | R&S FSW-K70 VSA User Manual <http://www.av.it.pt/Medidas/Data/Manuais%20&%20Tutoriais/69%20-%20FSW8/User%20Documentation/documents/Manuals/UserManual/FSW_K70_VSA_UserManual_en_10.pdf> |
| FSVR-B | R&S FSVR brochure PD 5214.3381.12 v02.00 <https://assets-us-01.kc-usercontent.com/ecb176a6-5a2e-0000-8943-84491e5fc8d1/a0f0315d-2565-405b-90b2-16f4eb413c0d/Rohde%20&%20Schwarz%20FSVR%20Real%20Time%20Spectrum%20Analyzer%20Product%20Brochure.pdf>; product page (discontinued, successor FSV3000) <https://www.rohde-schwarz.com/us/products/test-and-measurement/benchtop-analyzers/rs-fsvr-real-time-spectrum-analyzer_63493-11047.html> |
| KS-RTSA | Keysight PXA real-time spectrum analysis technical overview 5991-1748 <https://www.keysight.com/us/en/assets/7018-03791/technical-overviews/5991-1748.pdf> |
| KS-N9030B | Keysight N9030B data sheet 5992-1317 <https://www.keysight.com/us/en/assets/7018-05093/data-sheets/5992-1317.pdf>; option and product pages read as search snippets (keysight.com blocks fetching: snippet-marked) |
| KS-VSA | Keysight 89600 VSA product page, brochure 5990-6553, help files — read as search snippets (403 to the fetcher): snippet-marked |
| SPIKE | Signal Hound Spike user manual, HTML, <https://signalhound.com/sigdownloads/Spike/docs/html/index.html> (read in full) |
| SH-DEV | Signal Hound device manuals (snippets): BB60C <https://signalhound.com/sigdownloads/BB60C/BB60C-User-Manual.pdf> ("It has 27 MHz of real-time bandwidth"); SA44B <https://signalhound.com/sigdownloads/SA44B/SA44B-User-Manual.pdf> ("hardware-limited bandwidth of 250 KHz"); SM <https://signalhound.com/sigdownloads/SM200A/SM-User-Manual.pdf> ("160 MHz real-time spectrum analysis bandwidth") |
| SIGMF | SigMF Specification v1.2.6 <https://sigmf.org/>; <https://github.com/sigmf/SigMF>; gr-satellites docs <https://gr-satellites.readthedocs.io/en/latest/command_line.html> (snippet: "--sigmf can be used to read a SigMF Recording") |
| SDRPP | SDR++ <https://github.com/AlexandreRouma/SDRPlusPlus> (recorder `src/main.cpp`, readme, modules); manual <https://www.sdrpp.org/manual.pdf> |
| GQRX | GQRX <https://gqrx.dk/>; <https://github.com/gqrx-sdr/gqrx> (release tags; `src/applications/gqrx/mainwindow.cpp`) |
| SDRSHARP | SDR# users guide <https://www.rtl-sdr.com/sdrsharp-users-guide/> |
| SDRSHARP-2 | Airspy SDR# guide v3.3 <https://airspy.com/downloads/SDRSharp_The_Guide_v3.3_ENG.pdf> (excerpt; the URL now 404s — the content was read as a search-index excerpt); Airspy forum thread <https://groups.io/g/airspy/topic/help_me_understand_the/81348735> (snippet) |
| INSPECTRUM | inspectrum <https://github.com/miek/inspectrum> |
| URH | URH <https://github.com/jopohl/urh> (wiki "Supported signal file formats"; issue #1068) |
| REPO | this repository: doc/plugins/soapy.md, doc/plugins/rsa.md, doc/device_model.md, doc/measurement.md, doc/protocol.md, doc/webui.md, doc/plan.md, doc/audit/rsa.md and the code, cited file:line |

The FSW base manual's local copy is the one measurements.md cites; `~/Dokumenty/strata/v2/manuals/txt/` holds the FSH,
FieldFox, Rigol and Siglent manuals — none of those devices has an IQ stream in our plugins, so they carry no Q10 rows.

## 1. Who offers what

| Product | Real-time spectrum / persistence | Spectrogram | IQ views | Demodulation | Pulse | Recording / playback | Source |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Tektronix SignalVu-PC (RSA306B, RSA500A/600A, RSA7100A) | DPX: hit-count bitmap, persistence with decay, 100% POI with mask/density triggers (RSA500A: 15 µs min event in 40 MHz span); DPXogram: timestamped spectrum waterfall, saveable and replayable; DPX Split | DPX spectrogram (live 267 points/line, re-drawn up to 4001 when stopped, up to 60 000 traces) | Amplitude vs Time, Frequency vs Time, Phase vs Time, RF I&Q vs Time, Time overview | AM/FM/PM (SV54-DS: the base version enables analog modulation measurements; SV-PM marks the AM/FM/PM subgroups "(Option 21 only)" — the two sources disagree); digital modulation option: 27 types, constellation, EVM vs time, eye, symbol table, trellis | option: 29 measurements, Pulse-Ogram, Pulse Table, PDW export | `.tiq` (native save; IQSTREAM-to-disk), SIQ/MIDAS, `.r3f` IF recordings; playback with real-time emulation; SV56 Playback app analyses recordings incl. DPX spectrogram | SV-PM, SV-FAQ, DPX-P, RSA-PR, RSA5A-DS, RSA3B-DS, RSA7K-DS |
| R&S FSW Real-Time (options K161R, B512R, K512RE, U512R, B800R, K800RE) | Persistence Spectrum: occurrence-probability histogram (600 levels × 1001 frequency steps), granularity default 100 ms, single event visible up to 8 s, max-hold trace = indefinite persistence; frequency-mask trigger checked in hardware up to 600 000 times/s; key features: 800 MHz RT bandwidth, 0.46 µs POI, 500 MHz I/Q streaming; FFT rate is option-dependent — 2.4 million FFT/s with the 800 MHz option (FSW-UM:2357), ~1 million FFT/s in the FSW-RT manual's own key-features section (p.39 §6.1) | Spectrogram: gap-free history, frame = sweep time, up to 16 markers (one per frame), colour schemes Hot/Cold/Radar/Grayscale + curve shape; 3-D spectrogram; PVT waterfall (+3-D) | Multi Domain measurement: results in frequency and time domains; Power vs Time | MSRT mode: one capture, any number of secondary applications, common time marker | — (FSW Pulse app analyses `.iq.tar` files) | I/Q export (ch. 10 not readable in the mirror: unverified); digital baseband output B17 (sample rate = 1.25 × span, max 200 MHz); 40G I/Q streaming B517/B1017 | FSW-RT p.26–35, p.36–48, p.60–67; FSW-UM:2357 |
| R&S FSW spectrogram (swept, base unit) | — | trace evaluation method: frame = sweep, newest on top (frame 0), history depth up to 20 000 frames (≤1250 sweep points), select frame, timestamp, colour map, 3-D | — | — | — | store spectrogram results (`MMEM:STORe:SPECtrogram`) | FSW-UM §8.5.2 (Table 8-9, §8.5.2.2) |
| R&S FSW I/Q Analyzer (base-unit application) | — | — | Magnitude (level vs time), Spectrum (of captured I/Q), I/Q-Vector (connected line; record length = sweep points = 1001), Real/Imag separate diagrams, Marker Table, Marker Peak List; capture buffer: 400 Ms = 400×1024×1024 complex samples (§5.1); Table 5-1 gives 440 MSamples (461 373 440 = 440×1024×1024) for 100 Hz–200 MHz — the manual states both; analysis bandwidth = 0.8 × sample rate (0.4 × for I or Q only); trigger on I/Q magnitude | — | — | import/export I/Q data files (`.iq.tar`, annex A.4); file input source (Pulse app); web-browser preview of iq-tar | FSW-IQA ch. 2, 5, 6 |
| R&S FSW-K70 VSA (option) | — | — | error vector signal (EVM vs time), I/Q constellation (polar, rotated), frequency constellation; Result Summary; Symbol Table | single-carrier digitally modulated signals; EVM/MER, magnitude/phase/frequency/symbol-rate error, BER (needs a Known Data file of valid transmit sequences, K70-UM 3.2.1); EVM normalisation (mean reference / mean / max constellation power); limits on EVM, magnitude error, phase error (current/mean/peak) | — | — | K70-DS, K70-UM, FSW-UM:7303–7309 |
| R&S FSVR (discontinued RTSA; successor FSV3000) | spectrum with persistence ("colour coding that indicates how often a signal occurs"); frequency-mask trigger; 40 MHz RT bandwidth (100 Hz–40 MHz), 801 points/trace, RBW = RTBW/(100…400), 30 screen updates/s, 24 µs minimum event, 128 MHz sampling, ≥80% segment overlap | spectrogram for gapless display in the time domain | I/Q streaming for recording long RF sequences | — | — | I/Q streaming to record | FSVR-B |
| Keysight N9030B (PXA X-Series) + RTSA options RT1 (basic detection) / RT2 (optimum detection) | Density view: bitmap cells 0…1 (0 = no signal, 1 = constant presence) (snippet); persistence settable in seconds (snippet); RT bandwidth is option-dependent: up to 509.47 MHz analysis bandwidth with the wideband option (data sheet); a spec-guide snippet says 160 MHz (unverified — another option or revision) | spectrogram, holds 10 000 traces (snippet); Enhanced Display Package (EDP); simultaneous real-time spectrogram and power-vs-time; stepped density over wide spans | time-domain views in RTSA mode | — | — | spectrum-density record/playback option RTR (requires RT1/RT2) | KS-RTSA (read); KS-N9030B (snippets) |
| Keysight 89600 VSA | — | — | measurements based on time records; PSD, OBW, CCDF (snippet) | 75+ standards (5G NR, LTE, WCDMA, GSM/EDGE, WLAN ax/be, Bluetooth, Zigbee, 802.15.4 UWB, MILCOM, satellite — snippet); EVM, ACP, SEM, spectral flatness with pass/fail, pulse option (time metrics) | pulse analysis option: rise/fall, width, duty, PRF… | recordings saved/recalled as SDF/HDF5 (up to 2^63 samples/channel), import/export .binf/.bin/.csv/.mat/.txt; IF-magnitude trigger; real-time FMT initiates gap-free captures (snippets) | KS-VSA (snippets) |
| Signal Hound Spike | persistence display: colour = how often a signal appears (rare light blue → persistent red); standard mode accumulates recent sweeps; real-time mode accumulates ~2/3 s (1 600–400 000 FFTs per update by RBW); all Signal Hound analyzers run real-time (BB60C 27 MHz, SM200/435 160 MHz, SA44/124 250 kHz — SH-DEV); RT frame rate 4–30 fps (SA/BB) | spectrogram: one line per sweep; sweep depth; time density (accumulates fast sweeps); colour spectrum/grayscale; scale to ref level | I/Q analysis (zero span): AM, FM, PM plots | analog demod AM/FM (modulation rate ≤ 20 kHz, occupied bandwidth ≤ 200 kHz): carrier frequency/error, avg/peak/RMS power, modulation rate, SINAD, THD; digital demod PSK/QAM/ASK/FSK/custom; audio player | pulse analysis: CW/chirp/Barker detection, >50 000-pulse history, pulse metrics per IEEE 181-2025 (manual, Pulse Analysis: "Detailed pulse metrics per IEEE 181-2025" — re-fetched 2026-12-18), PDW CSV export | zero-span I/Q recordings in SigMF (signed 16-bit I/Q LE); sweep recordings `.shr` (plays back BBR); I/Q Recorder utility; playback keeps all measurements active (markers, traces, channel power, persistence, spectrogram) | SPIKE, SH-DEV |
| GQRX | — | waterfall under the FFT; adaptive averaging affects the FFT plot but not the waterfall; user-settable time span up to 24 h (v2.5) | I/Q recorder tool (Ctrl+I): record, play back in Raw mode | AM, SSB, CW, FM-N, FM-W; NOAA APT | — | raw cf32 recordings (no metadata; filename holds freq and rate); SigMF recordings from v2.17.1 (release notes: "New: I/Q tool can save recordings in SigMF format"); playback of its own raw files only | GQRX |
| SDR# | — | panadapter + waterfall (gradient, S-/W-attack/decay, mark peaks) | baseband recorder ("Baseband" checkbox) | NFM, WFM, AM, LSB/USB, CW, DSB, RAW | — | recordings to `.wav` (sample format chosen at record time; WAV SDR#/FULL/RF64 and "Baseband File (.wav)": SDRSHARP-2); playback "IQ File (*.wav)" | SDRSHARP, SDRSHARP-2 |
| SDR++ | — | full waterfall | file source plays back recorded IQ (manual: offset, decimation) | AM, CW, DSB, LSB/USB, NFM, WFM, RAW | — | baseband recordings as 2-channel 16-bit WAV (manual: "Baseband recordings are 16 bit signed samples", 4 GB ceiling); audio recordings | SDRPP |
| inspectrum | — | offline spectrogram with zoom/pan | plots of amplitude, frequency, phase and IQ samples; cursors for period, symbol rate, symbol extraction; export of filtered/demodulated data | — | — | reads sigmf, cf32/fc32/cfile, cs16/sc16/c16, cs8/sc8/c8, cu8/uc8 and real formats; default cf32; 100 GB+ files; 64-bit truncated to 32 | INSPECTRUM |
| URH | — | spectrogram with selection | protocol investigation: automatic modulation detection → bits; replay to TX-capable devices (BladeRF, HackRF, rad1o, LimeSDR, PlutoSDR, USRP) | demodulation of many protocols | — | reads `.complex` (complex64, default), complex16u/16s, complex32u/32s, `.wav` (PCM); no native SigMF (open issue #1068); repository archived 2026-03-29 (GitHub repo page: "This repository was archived by the owner on Mar 29, 2026") | URH |
| SigMF | — | — | — | — | — | open standard for recorded samples: `.sigmf-meta` (JSON: global, captures, annotations) + `.sigmf-data`; `datatype` required, field description states `default : cf32_le`; complex interleaved I first; v1.2.6; read by inspectrum, GNU Radio, gr-satellites; written by GQRX | SIGMF |

"DPXogram" is a real Tektronix term: "a waterfall-type display that accumulates spectrum traces in a scrolling
strip-chart fashion", supported on the RSA300/500/600 and RSA5100/6100/7100 series and in SignalVu-PC (TEK-BLOG
snippet; SV-PM lists "DPX (Spectrum, DPXogram, and Split only)" and the `DISPlay:DPX:DGRam:*` SCPI tree). The Keysight
sources never use "DPX": the equivalent is the Density view. Signal Hound does not use "DPX" either.

## 2. Persistence and density: what a pixel is, how it decays

| Display | A pixel / value is | Decay and persistence | Settings a source states | Source |
| --- | --- | --- | --- | --- |
| Tek DPX | frequency × amplitude × hit count ("some instruments can be upgraded to enable … Density in place of hit count"); a grid of counting cells increments each time it receives a waveform point | every cell multiplied by `decayFactor` each frame, derived from `persistenceTimeSec`; `infinitePersistence` keeps every point; `showOnlyTrigFrame` shows only trigger frames | span ≤ 40 MHz (RSA300/500/600); frames of ~50 ms holding up to 14 600 waveforms → ~20 bitmap updates/s (RSA6000-class primer); up to 292 000 spectra/s (RSA6000 class, DPX-P — our RSA507A bench: 843 FFTs per 19.2 ms ≈ 44 000 spectra/s, rsa.md); an event must last through two consecutive records for accurate amplitude | DPX-P; RSA-PR (`DPX_SetParameters`, `DPX_GetFrameBuffer`) |
| our RSA bench read-back | bitmap `float` 801 × 201 = 161 001 values, row 0 at yTop; a value is a hit count with decay: a settled frame's columns sum to ~1440 (persistence time 1 s), a tone column reaches ~1500, noise ~80; `decayFactor` read back 0.5 | as above | `DPX_GetSettings` answers bitmap size, trace length, decay 0.5, actual RBW | REPO doc/plugins/rsa.md |
| FSW RT Persistence Spectrum | occurrence probability: an initially empty matrix of 600 power levels × 1001 frequency steps, updated after every FFT, normalised to the maximum achievable count | frame per persistence granularity (default: 100 ms of data per frame); a single event stays visible up to 8 s; persistence 0 s removes it; the max-hold trace is time-independent ("indefinite persistence") | persistence duration; granularity; no detector needed (the display evaluates the individual FFTs; the detector setting affects only the max-hold values) | FSW-RT p.30–31, p.60–65 |
| Keysight Density view | bitmap cells are floats 0…1, 0 = no signal, 1 = constant signal presence (snippet) | persistence settable in seconds (an example shows 1.5 s) (snippet) | Density view + Persistence under View/Display (snippet) | KS-N9030B (snippets; unverified) |
| Spike persistence | colour represents how often a signal appears (rare → light blue, persistent → blue/green/red) | standard mode: accumulation of the most recent sweeps; real-time mode: accumulation of ~2/3 s of spectrum data (1 600–400 000 FFTs per update by RBW); intensity control | Persistence enable; Intensity | SPIKE |

The DPX algorithm in one line (DPX-P, RSA-PR): dedicated hardware computes FFTs continuously, each spectrum is plotted
into the counting-cell grid, and each frame the whole grid is multiplied by the decay factor — so a cell's value is an
exponentially decayed hit count, and the colour maps the count. Our kernel measurement (§7) shows reproducing that in the server is
cheap: the whole-bitmap decay multiply is ~10 µs, lost in the noise of the frame cost. What costs is the FFT rate —
a DPX frame holds 843 FFTs (rsa.md), so persistence is priced by the FFT choice (§7).

## 3. Spectrograms: what a row is, history, colour

| Product | One row / line is | History | Settings a source states | Source |
| --- | --- | --- | --- | --- |
| SignalVu DPX spectrogram | one spectrum line (FFTs combined by the chosen detection: +peak, −peak or average; the engine peak-detects up to 292 000 spectra before outputting one line (RSA6000 class, DPX-P; our RSA507A bench: 843 FFTs/frame ≈ 44 000/s, rsa.md)) | up to 60 000 traces; live display uses a 267-point-per-line bitmap, re-drawn from memory with up to 4001 points when stopped; spectrum line time 110 µs to 6400 s | `DPX_SetSogramParameters(timePerBitmapLine, timeResolution ≥ 1 ms, maxPower, minPower)`; `sogramBitmap` is `uint8`, one increment = (maxPower − minPower)/254, first row = latest time; SCPI `[SENSe]:SGRam:*` (RBW, colour max/min, time/div, spectra/line, overlap %, waterfall enable) | DPX-P; RSA-PR; SV-PM |
| our RSA bench | `sogramBitmap` `uint8` 267 × 500 = 133 500 for an 801-point spectrum, `sogramBitmapNumValidLines` growing to 500, timestamp + trigger flag per line; hi-res lines: `DPX_GetSogramHiResLine` returns 801 `int16` with `dataSF` 0.0061037 (dBm = value × SF), ~1000 lines/s (1.04 ms a line) | as captured | `DPX_SetSogramParameters` 0.1 s gave ~500 lines/s ("a line a time of `timePerBitmapLine / 50`, unexplained" — REPO rsa.md) | REPO doc/plugins/rsa.md |
| FSW RT spectrogram | one frame = one sweep time (the FFTs of that period combined by the detector: Positive Peak default, Negative Peak, Average, Sample) | gap-free history, "the most recently recorded frame at the top (frame number 0)", older frames negative indices; history depth user-configurable (the range is in §9.3, not in the mirror: unverified); frame count can average several sweeps per frame | up to 16 markers (each on its own frame); data zoom only (factor restricted to 10% of the span, free-run only); colour schemes Hot/Cold/Radar/Grayscale, colour-curve shape (linear default, shape 0; non-linear −0.5), value range; postprocessing blind time shows as black lines | FSW-RT p.28, p.40, p.46–59 |
| FSW swept spectrogram | one frame = one sweep (the detector maps samples to sweep points) | history depth by sweep points: ≤1250 → 20 000 frames, 2001 → 12 488, 4001 → 6247, 8001 → 3124 (Table 8-9); oldest deleted when full | state Split/Full/Off; 3-D state; Select Frame (loads the frame's trace into the Spectrum window); timestamp; colour map; 3-D display depth; clear | FSW-UM §8.5.2 (Table 8-9, §8.5.2.2) |
| FSW PVT waterfall | one frame = one PVT sweep time (time domain: power vs time per frame) | same history mechanism; trigger-aligned frames | separate PVT sweep time | FSW-RT p.33, p.46, p.49 |
| Spike spectrogram | one stored sweep per horizontal line | Sweep Depth = number of stored spectrums, oldest removed | Time Density (minimum time per stored spectrum; fast sweeps accumulate), auto scrolling, colour spectrum/grayscale, scale to ref level, min/max colour (dBm) | SPIKE |
| GQRX waterfall | one FFT plot row per update | adaptive averaging affects the FFT plot but not the waterfall; time span up to 24 h (v2.5) | Pandapter ⇔ WF slider; waterfall saved to graphics file | GQRX |
| ours: P5m waterfall | one row per received trace frame, drawn in the browser (canvas), per-pixel maximum (`resampleMax`), turbo/gray/heat palettes, colour scale tied to the plot's level axis, 300 rows | browser-side history of received frames | switch per plot; 1.15 ms a row at 10001 points; open: one channel only | REPO doc/plan.md, doc/webui.md, webui/src/lib/waterfall.ts, webui/src/WaterfallView.svelte |

The owner's "one design for the spectrogram and the persistence views" (§8) has a common shape in every source: rows
of spectra over time (spectrogram) and hit counts over frequency × level (persistence), both produced where the data
is captured — in hardware for the vendors, in the server for us.

## 4. IQ views and demodulation

| Product | IQ views | Demodulation | Source |
| --- | --- | --- | --- |
| SignalVu-PC | "General signal viewing: Amplitude vs Time, DPX (Spectrum, DPXogram, and Split only), Frequency vs Time, Phase vs Time, RF I&Q vs Time, Spectrogram, Spectrum, Time overview". Amplitude vs Time: bandwidth, method SPAN/TDBW, max trace points. Frequency vs Time: center/span/start/stop/step, max drift location. Phase vs Time: same + horizontal scale. RF I&Q vs Time: `FETCh:IQVTime:I?` / `:Q?`. Time overview: set acquisition and analysis times for deep analysis | analog AM/FM/PM (SV-PM marks the subgroups "(Option 21 only)"; SV54-DS says the base version enables analog modulation — the sources disagree): measurement bandwidth, carrier amplitude detection, burst threshold, frequency offset + auto search, phase offset; delta-marker readouts in % (AM), Hz (FM), degrees (PM). DPX audio demod: type, gain, RX bandwidth, tune, de-emphasis. Digital (SVM option): 27 modulation types (π/2DBPSK … 32APSK), Constellation, Demod I&Q vs Time, EVM vs Time, Eye Diagram, Freq/Mag/Phase error vs Time, Signal quality, Symbol table, Trellis, user filters; per-standard options (WLAN, P25, Bluetooth, LTE, OFDM, 5GNR, 802.11ad offline). SV-PM carries the digital-demod setup SCPI (`[SENSe]:DDEMod:MODulation:TYPE` and the per-standard selects); the full demod-parameter set beyond those: unverified | SV-PM; RSA7K-DS; SV54-DS snippet (base version "enables real-time spectrum analysis, RF power and statistics, spectrograms, amplitude, frequency and phase vs. time, and analog modulation measurements") |
| FSW I/Q Analyzer | Magnitude (level in the time domain), Spectrum (frequency spectrum of the captured I/Q), I/Q-Vector (samples connected by a line; record length must equal the sweep points, 1001), Real/Imag (I/Q) in separate diagrams, Marker Table, Marker Peak List; up to 6 evaluations at a time (SmartGrid, FW 1.60+); time and frequency-domain measurements on the captured I/Q (max RBW 1 MHz) | — (the FSW's demodulation apps are separate; marker demodulation (AM/FM/PM audio) is a general marker function, unavailable for I/Q-based data: FSW-UM §8.3.4.7; FSW-IQA: not available for time and frequency-domain measurements in multistandard mode) | FSW-IQA ch. 2, 5 |
| FSW-K70 VSA | error vector signal (EVM vs time), I/Q constellation (polar diagram), rotated constellation, frequency constellation; display points per symbol 1…32 (discrete: 1, 2, 4, 8, 16, 32); Result Summary; Symbol Table (hex, pattern definition, detected patterns in green) | Modulation Accuracy: EVM (RMS/peak), MER, magnitude error, phase error, frequency error, symbol-rate error, BER: compares the transmitted bits with the determined symbol decision bits, requires a Known Data file of valid transmit sequences; EVM normalisation: mean reference power, mean/max constellation power; offset EVM for OQPSK; limits on current/mean/peak of EVM, magnitude error, phase error; residual EVM per standard (e.g. WCDMA CPICH) | K70-DS; K70-UM 3.2.1, 3.2.29, 3.2.30 |
| 89600 VSA | measurements based on time records; time tools with gate markers (snippet) | 75+ standards (snippet list: 5G NR, 5GTF, LTE-Advanced, LTE, WCDMA/HSPA+, GSM/EDGE, cdma2000, TD-SCDMA, WLAN 802.11be/ax/n/ac/a/b/g/j/p, WiMax, Bluetooth, Zigbee, RFID, 802.15.4 HRP UWB); EVM, ACP, SEM side by side (snippet); spectral flatness with standard pass/fail (VSA2025, snippet); custom OFDM option (snippet); channel power and spurious for VSA specifically: NOT FOUND in sources read — unverified | KS-VSA (snippets) |
| Spike | I/Q analysis (zero span): "demodulate AM, FM, and PM modulation schemes and display the results through multiple configurable plots" | analog demod AM/FM (rate ≤ 20 kHz, occupied ≤ 200 kHz): carrier frequency, carrier error, avg/peak/RMS power, modulation rate, SINAD, THD; plots AM Time Domain, AM Spectrum, FM Time Domain, FM Spectrum, Analysis Summary; digital demod PSK/QAM/ASK/FSK/custom constellations; audio player ("plays broadcast audio demodulated from the input signal") | SPIKE |
| ours today | the IQ views are I/Q, amplitude, frequency and phase against time, the constellation, and the demodulated AM, FM or PM signal with its spectrum ([web UI](../webui.md#iq-views)); the view list besides them is trace, waterfall, vna_logmag, vna_smith, vna_magphase, vna_vswr, vna_phase, vna_polar, vna_delay, vna_time; the waterfall refuses an iq stream; an iq-only device gets a "streaming" chip | the server computes the spectrum, the views over time and the analog demodulation ([measurement](../measurement.md#demodulation-of-iq)), no digital demodulation and no audio; the plugins' own IQ-derived output is the plugin's zero-span envelope (soapy: the single centre bin; RSA: IQBLK detectors) | REPO webui/src/lib/views.ts, views.test.ts, rail.ts, plugins/soapy/src/acquire.cpp, doc/plugins/rsa.md |

Our devices with IQ: SDR (LimeSDR, LibreSDR), RSA (IQSTREAM + IQBLK) and sim. FSH and tSA have no iq stream (tSA has
device `measure am`/`fm` results — measurements.md §A, marked unverified there). A demodulation from IQ is therefore always a server computation
(owner rule), and with no modulated source on the bench beyond the sim's tone, anything needing one is built and marked
unverified (task rule).

## 5. Recording and playback of IQ

| Product | Format | What it holds / notes | Source |
| --- | --- | --- | --- |
| Tek `.tiq` | native SignalVu-PC save; IQSTREAM-to-disk destination `IQSOD_FILE_TIQ` | "TIQ format files only allow Int32 or Int16 data types"; IQ values interleaved I/Q regardless of destination; MDO-origin `.tiq` data is not calibrated; binary layout: no spec found — unverified | SV-FAQ; RSA-PR |
| Tek SIQ / MIDAS | `IQSOD_FILE_SIQ` (`.siq`, header + data), `IQSOD_FILE_SIQ_SPLIT` (`.siqh` + `.siqd`), `IQSOD_FILE_MIDAS(_DET)` (`.cdif`, `.det`; the IF stream has its own `IFSOD_FILE_MIDAS(_DET)`) | SIQ header example: `RSASIQHT:1024,1`, FileDateTime, Hardware, CenterFrequency, SampleRate, AcqBandwidth, `NumberFormat:IQ-Int16` | RSA-PR |
| Tek `.r3f` | IFSTREAM disk output (raw IF, not baseband) | single file: 16 kB configuration block ("Tektronix RSA300 Data File" ID) + data; "File Data Type — 161 = 16 bit integer IF samples (112e6 samples/sec, usable bandwidth 40e6 Hz)"; raw structure = `.r3h` + `.r3a`; "The API can only play back files in the `.r3f` format" | RSA-PR |
| Tek playback | `PLAYBACK_OpenDiskFile` (start/stop percentage, loop, `emulateRealTime`: "processed in a fashion indistinguishable from a live connection"); SignalVu-PC opens files up to 16 GB and analyses any 1 GB; SV56 Playback app: all measurements including DPX spectrogram, minimum-signal-duration specs maintained, AM/FM audio demod | recordings of the device's own IQ/IF | RSA-PR; RSA7K-DS; SV-FAQ; RSA3B-DS testequity copy: "SV56 Playback allows for complete analysis by all SignalVu-PC measurements, including DPX Spectrogram. Minimum signal duration specifications are maintained during playback." |
| R&S `.iq.tar` | I/Q Analyzer import/export; file input source (Pulse app analyses a stored file); "The iq-tar file format allows you to preview the I/Q data in a web browser" | annex A.4 (read): a `.tar` archive, not compressed, holding one I/Q parameter XML file (meta information, e.g. the sample rate), one I/Q data binary file (e.g. `xyz.complex.float32`) and an optional preview XSLT; the data is readable directly inside the archive | FSW-IQA §5.4.5, annex A.4 |
| R&S I/Q out | digital baseband output B17: "sample rate = 1.25 * span", max 200 MHz (max 160 MHz span with B512R/B800R); 40G I/Q streaming B517/B1017: "raw, unprocessed I/Q data … to the QSFP+ connector"; RT I/Q export ch. 10: not in the mirror — unverified | live output, not a file | FSW-RT p.66–67, p.82–83 |
| Keysight 89600 VSA | recordings saved/recalled as SDF/HDF5 ("saving the recording in SDF (Fast) format is faster"; "up to 2^63 samples per channel"); import/export `.binf`, `.bin`, `.csv`, `.mat`, `.txt`; demo signals recalled from File > Recall > Recall Demo | `.wfm` is the Signal Studio generator waveform format, not a VSA recording (snippet) | KS-VSA (snippets; unverified) |
| Spike | zero-span I/Q recordings: "recorded in SigMF© format" — one metadata + one data file; data = signed 16-bit I/Q little endian (−32768…+32767 = −1.0…+1.0); "Spike records and processes only the first capture per file"; sweep recordings `.shr` (v3.1.13+, plays back BBR); I/Q Recorder utility (default "binary 16-bit complex integers"); playback: zero-span I/Q playback panel; sweep playback keeps markers, traces, channel power, persistence and spectrogram active; example "a 5-second capture with a BB60C at full sample rate = 40 MS/s × 5 × 4 = 800 MB"; re-transmitting a recording needs a VSG | SigMF is the interop choice of an RTSA vendor | SPIKE |
| GQRX | raw cf32: "interleaved float32 I/Q", no metadata, filename `gqrx_DATE_TIME_FREQ_RATE_fc.raw`; SigMF from v2.17.1 (`core:datatype cf32_le/be`, `core:sample_rate` = the decimated rate, `core:frequency`, `core:datetime`); playback: built-in IQ player in Raw mode; "Gqrx can not play IQ files in wav format. Only raw files recorded by itself" (the maintainer, <https://groups.google.com/g/gqrx/c/P9zvDAkmIT8>) | recordings made at the decimated rate | GQRX |
| SDR# | baseband recordings `.wav` (sample format chosen at record time — the guide's "lowest 8 Bit PCM option"; 16/32-bit: unverified; variants WAV SDR#/FULL/RF64 and the "Baseband File (.wav)" playback item: SDRSHARP-2); playback "IQ File (*.wav)" (guide); WAV header internals: undocumented — unverified | records the tuned bandwidth (~2 MHz on RTL-SDR) | SDRSHARP, SDRSHARP-2 |
| SDR++ | baseband recordings: 2-channel WAV, "16 bit signed samples"; the manual: "Audio and baseband (IQ) recordings are in the .WAV format and have a maximum file size of 4GB"; filename template `$t_$f_$h-$m-$s_$d-$M-$y`; playback via the file source (manual: "you can apply an offset and decimation etc."); SigMF: NOT FOUND in sources searched | recorded at the frontend sample rate | SDRPP |
| inspectrum | reads `*.sigmf-meta`+`*.sigmf-data`, `*.cf32`/`*.fc32`/`*.cfile`, `*.cs16`/`*.sc16`/`*.c16`, `*.cs8`/`*.sc8`/`*.c8`, `*.cu8`/`*.uc8` and real formats; default cf32; 64-bit samples truncated to 32 | offline analysis only (no live receive, no playback) | INSPECTRUM |
| URH | reads `.complex` (complex64: 32-bit float I and Q — default), `.complex16u/16s`, `.complex32u/32s`, `.wav` (PCM, uncompressed); no native SigMF (issue #1068 open); replay transmits through TX-capable devices | protocol analysis; repo archived 2026-03 | URH |
| SigMF spec | `.sigmf-meta` JSON with three top-level objects `global`, `captures`, `annotations`; global requires `datatype` — the field table marks it Required and its description states `default : cf32_le` (sigmf.org, fetched 2026-12-18) — and `version`; optional `sample_rate`, author, hw, description, license, sha512, num_channels, geolocation…; captures require `sample_start`, may carry `datetime`, `frequency` (the centre frequency in Hz), `global_index`, `header_bytes`; annotations carry `sample_start`, `sample_count`, `freq_lower_edge`, `freq_upper_edge`, `label`, `comment`…; "Complex samples MUST be interleaved, with the in-phase component first"; collections `.sigmf-collection`, archives `.sigmf`; v1.2.6. There is no `core:frequency_range` (captures carry the centre `frequency`) — the agent's query found none | the interchange standard; readers: inspectrum, GNU Radio source/sink, gr-satellites, libsigmf (C++), sigmf (Python); writer: GQRX | SIGMF |

In this repository the server records an IQ stream to SigMF (`cf32_le`, one channel; doc/protocol.md, IQ
recordings) and the `file` plugin plays SigMF recordings back, its own and other tools' (doc/plugins/file.md). Test
data also follows a cf32 + JSON convention: ".cf32 files are interleaved float32 I, Q in volts at the 50 Ω input (power
in W is (I² + Q²)/100)", with the settings and expected levels in the JSON (doc/plugins/rsa.md, the `RsaRecordings`
tests). Those files have no SigMF metadata, so the `file` plugin does not list them.

## 6. What our devices can deliver (measured rates)

| Device | IQ rate, measured sustained | Bytes/s (CF32 = 8 B/complex sample) | Stream and blocks | DPX / persistence native | Source |
| --- | --- | --- | --- | --- | --- |
| LimeSDR | 50 MS/s (61.44 not sustained: 1 gap; CS16 only 25 MS/s — the conversion costs more than the radix-2 FFT, so the plugin keeps CF32) | 400 MB/s | stream `iq`, blocks = fft_size; trace bounded to 30 frames/s; server statistics count 12 237 frames/s at 50 MS/s (iq included); unwatched iq blocks still produced (~41% of one core at 50 MS/s) | no | REPO doc/plugins/soapy.md, doc/plan.md |
| LibreSDR | 8 MS/s — the device's own cap, identical over USB and Ethernet and for CF32 and CS16 | 64 MB/s | stream `iq`; 10 s at 2 MS/s: 4929 frames, 20 189 184 samples, 0 gaps | no | REPO doc/plugins/soapy.md |
| RSA507A (detached) | every rate 56 MS/s / 2^N sustained (56 MS/s = 448 MB/s, 427 blocks/s; blocks 131072 → 256 samples by rate) | 448 MB/s at 56 MS/s | mode `iq`: stream `rx`, channel `rx[1]` complex in V at the 50 Ω input, `x` a Grid in s from 112 MHz ticks, gap/overload from `IQSTRM_STATUS_*`; IQBLK zero-span blocks up to 2.25 s; implemented in the plugin | DPX probed only, no plugin function ("DPX is not offered yet"): bitmap float 801×201 hit counts with decay (read back 0.5), 3 traces (max hold/min/average, W), sogram uint8 267×500, hi-res lines int16×801 (dataSF 0.0061037), frame rates 14.8–55.9 fps by settings | REPO doc/plugins/rsa.md, 460–489; plugins/rsa/src/schema.cpp |
| sim | 1, 2 or 4 MS/s (allowed set), paced in real time | 8–32 MB/s | mode `iq`: stream `rx`, blocks of 4096 complex samples, unit "" (full scale), a tone, unmodulated or with AM, FM, PM or PSK (`tone.modulation`), + −60 dBFS noise; `iq.center`, `iq.overflow_every` | no | REPO plugins/sim/src/acquire.cpp, schema.cpp |
| FSH, tSA | no iq stream | — | — | no | REPO (plugins carry no iq kind; tSA has device `measure am/fm` results, measurements.md §A, unverified there) |

Recordings available offline (no device needed):

- `plugins/rsa/tests/data/`: `iq_tone_n4.cf32` / `iq_noise_n4.cf32` (3.5 MS/s, bandwidth 2.5 MHz, 131 072 samples = 37 ms; tone mean −49.91 dBm, DC −49.96; noise mean −69.63), `iq_tone_n9.cf32` / `iq_noise_n9.cf32` (109.375 kS/s, bandwidth 78.125 kHz, 1.2 s; tone −49.94, noise −84.67 dBm), each with a JSON stating settings and levels, plus `dpx_cw_span10M_rbw100k_w801.traces.f32` (3 × 801 W); loaded by `RsaRecordings.EveryIqCaptureHasItsStatedSettingsAndLevel` and `RsaRecordings.TheDpxCaptureHasItsStatedShapeAndTheToneAtItsLevel` (REPO doc/plugins/rsa.md, 388).
- `~/Dokumenty/strata/rsa_captures/` (outside the repository): for `dpx_cw_span10M_rbw100k_w801` (tone), `dpx_noise_…` (generator off) and `dpx_sogram_cw_…` (tone, spectrogram on), frames 1–3 with `.bitmap.f32` (161 001 float32 = 801 × 201, row 0 at −20 dBm, bottom −100 dBm), `.traces.f32` (3 × 801 float32, W), `.sogram.u8` (267 × 500, spectrogram run only) and `.json` (span 10 MHz, RBW 100 kHz — actual 99 988.1 — center 1 GHz, 843 FFTs/frame, bitmap and trace sizes, y top/bottom) (REPO doc/plugins/rsa.md).
- The probes that made them (`~/Dokumenty/strata/rsa_probes/`): `dpxprobe.cpp` (runs DPX at a span/RBW/width, dumps frames 1–3, prints frame rates and gaps, reads hi-res sogram lines), `iqprobe.cpp` (IQSTREAM rate ladder N = 0…12: measures sustained rate, block lengths, flags, timestamp units), `iqcapture.cpp` (captures N samples of IQSTREAM to `.cf32` + JSON with the measured mean and DC power — the source of the repo's test data).

What a DPX/persistence design can test against these offline: (1) the bitmap format — row = (yTop − level)/(yTop −
yBottom) × 200, a tone at −50 dBm with yTop −20/yBottom −100 sits in row 75, hit counts decay (column sums ~1440 at
1 s persistence, tone column max ~1500, noise ~80) — against the `dpx_cw`/`dpx_noise` captures; (2) the spectrogram
format — uint8, increment (maxPower − minPower)/254, newest row first — against `dpx_sogram_cw`; (3) a server-computed
spectrum, spectrogram and persistence from `iq_tone_n4`/`iq_tone_n9`: the tone in the centre bin at −50 ± 1.5 dB and
the noise captures below −65 dBm; (4) when the RSA is attached again: record IQ and the native DPX of the same signal
and compare a server-computed persistence bitmap with the native one (the advanced-tier hardware test). The tone and
noise levels above are the captures' own JSON; the row-75 and decay figures are rsa.md.

## 7. Data path: what today's iq path can and cannot carry

Today, in code (REPO):

- Raw IQ does not reach a browser: the web UI watches trace streams only. The server computes a spectrum from every
  `iq` stream with `iq.center` and `iq.sample_rate` (stream `<id>.spectrum`, doc/measurement.md) and, from the same stream, `<id>.time` and `<id>.constellation`; the trace views,
  markers, measurements and the browser-side waterfall take like a device's own trace.
- A frame is one binary WebSocket message: a JSON header and float32 channels, complex interleaved re, im
  (doc/protocol.md, Binary frames).
- Delivery modes `latest`, `all` and `none` are per client and stream (doc/protocol.md, Delivery).
- Layer 2 is trace-only; nothing computes a spectrogram or a persistence bitmap from IQ. The 2-D frame mechanism
  (`Frame::y`) carries the sim's `dpx` persistence and spectrogram.
- Unwatched devices do not acquire; a recording keeps its device acquiring.

What cannot go to a browser: a 50 MS/s CF32 stream is 400 MB/s and the RSA's 56 MS/s is 448 MB/s (rsa.md) —
2–3 orders of magnitude above what a browser WebSocket path carries at a usable frame rate (P5j measured the UI at
trace rates; no iq measurement exists). Every view must therefore be reduced in the server. What the server can send
(computed from the frame sizes below): a spectrogram row of 801 float32 is 3.2 KB (60 rows/s = 0.2 MB/s), a
persistence bitmap 801 × 201 float32 is 0.64 MB (10 fps = 6.4 MB/s; as uint8, 0.16 MB = 1.6 MB/s), an I/Q-vs-time
envelope of 1000 points is 4 KB, a constellation cloud of 10 000 samples is 80 KB. All fit the `latest` frame path —
with one caveat: a one-row spectrogram frame under `latest` can drop rows (a newer frame replaces an unsent one,
send_queue.cpp). That is the semantics P5m has today (a slow browser stacks fewer rows), and P8's real `all`
queue removes the drops when derived streams need them (§8).

Measured kernels (scratch `~/Dokumenty/strata/agents/q10/measure.cpp`, rewritten for this round; three builds, the
flags quoted: `g++ -O2` scalar radix-2 — the same algorithm family as the plugin's FFT,
plugins/soapy/src/acquire.cpp; `g++ -O2 -fcx-limited-range`, the same source with the flag; and `g++ -O2`
with pocketfft — the repository's own dependency (cmake/requirements.cmake), header-only, built with
`POCKETFFT_NO_MULTITHREADING` as the repository build sets it). Method: the input is restored before every timed
transform (an untimed memcpy from a pre-generated window that is never written) and every output is checked finite,
so a transform that diverges on repeated use cannot produce a number here — the earlier benchmark's artefact (the
same buffer re-transformed until inf/NaN, which inflated the old times) is gone. This PC, single core, g++ 16.0.1;
run-to-run variance ±5%, all builds re-run.

| FFT, in place, complex float | N=256 | N=1024 | N=4096 | N=16384 |
| --- | --- | --- | --- | --- |
| scalar radix-2, `-O2` | 2.42 µs (413k spectra/s) | 11.68 µs (85.6k/s) | 56.36 µs (17.7k/s) | 291.0 µs (3.4k/s) |
| scalar radix-2, `-O2 -fcx-limited-range` | 3.61 µs (277k/s) | 16.47 µs (60.7k/s) | 78.16 µs (12.8k/s) | 390.5 µs (2.6k/s) |
| pocketfft, `-O2` | 1.85 µs (540k/s) | 7.51 µs (133.1k/s) | 33.11 µs (30.2k/s) | 183.7 µs (5.4k/s) |

`-fcx-limited-range` is stably ~40% slower than plain `-O2` on this machine (reproduced over two runs); the review's
machine measured it 2.4× faster than plain `-O2`. The flag's effect is compiler- and machine-dependent — pocketfft is
fastest on this machine either way and is the dependency the repository already carries, so the derived costs below
are given for pocketfft and for the scalar build.

| Row / frame kernel | scalar `-O2` | pocketfft `-O2` |
| --- | --- | --- |
| one spectrogram row (Hann + FFT + magnitude + per-pixel max into 801 columns), N=1024 | 17.78 µs (56.2k rows/s) | 12.92 µs (77.4k/s) |
| same, N=4096 | 75.50 µs (13.2k/s) | 52.99 µs (18.9k/s) |
| one DPX-shaped persistence frame: 843 FFTs at 50% overlap (rsa.md) mapped into the 801×201 bitmap (row = (yTop−level)/(yTop−yBottom)×200, clamped, hit incremented), then the whole bitmap × decay 0.5 | N=1024: 13.76 ms (72.7 frames/s); N=4096: 54.42 ms (18.4/s) | N=1024: 10.30 ms (97.1 frames/s); N=4096: 34.23 ms (29.2/s) |
| complex decimation: 31-tap FIR (Hann-windowed sinc, cutoff 0.45×fs_out, DC gain 1) computed at the decimated positions | D=50: 1632 M input samples/s; D=25: 1572; D=8: 635 | D=50: 1666 M/s; D=25: 1541; D=8: 628 |
| dB envelope (\|z\| + log10) | 274 M samples/s | 272 M samples/s |

The decimation filter runs only at the output positions (y[k] = Σₜ h[t]·x[kD+t−15]): with D=50 and 31 taps, 31 of
every 50 inputs are read and 19 are never touched. A full-rate filter followed by decimation would cost ~D× more and
is not what the design would run (that form at 50 MS/s with 31 taps is ~1 core on its own).

Costs computed from those numbers (requirement ÷ measured rate), against the Cost rule (layer 2 stays within 10 ms
per trace frame, doc/measurement.md):

- Display-rate spectrogram (60 rows/s, N=4096): 3.2 ms/s ≈ 0.3% of one core (pocketfft), 4.5 ms/s ≈ 0.45% (scalar).
  Persistence is not priced per display frame: a DPX frame accumulates the hits of every FFT (843, rsa.md), so
  its cost is the FFT rate — next bullet.
- Gap-free real-time spectrum at 50 MS/s (every sample in every FFT, as the vendors do; requirement = R/N ×
  (1 + overlap)):
  - N=1024, 50% overlap: 97 700 FFT/s → 0.73 cores (pocketfft), 1.14 (scalar), 1.61 (scalar `-fcx`)
  - N=1024, 75%: 195 300/s → 1.47 / 2.28 / 2.80
  - N=4096, 50%: 24 400/s → 0.81 / 1.38 / 1.91 (the review's "~1.3 cores scalar" is this row)
  - N=4096, 75%: 48 800/s → 1.62 / 2.76 / 3.81
  At 8 MS/s (LibreSDR): N=1024 50% → 0.12 / 0.18 cores; N=4096 75% → 0.26 / 0.44. Everything fits a core at 8 MS/s.
- Persistence gap-free at 50 MS/s (a frame of 843 FFTs at 50% overlap covers ~432k new samples = 8.65 ms of signal →
  116 frames/s): 1.19 cores (pocketfft, N=1024), 1.59 (scalar); at N=4096: 0.99 / 1.57. At 8 MS/s (18.5 frames/s):
  0.19 / 0.25. The RSA's own DPX does 52.7 frames/s in hardware (rsa.md): our software persistence on one core
  exceeds the RSA's frame rate, but gap-free coverage of a 50 MS/s stream needs ~1.2 cores.
- Decimation to 1 MS/s output: 3.0% of one core at 50 MS/s (D=50), 1.3% at 8 MS/s (D=8) — the earlier "~10.5%" was
  a boxcar on real floats; the review's "~21%" assumed a full-rate complex filter. The measured form (31-tap FIR at
  the output positions) is 3.0%/1.3%. The dB envelope at 50 MS/s is 18% of one core, at 8 MS/s 3%.
- The vendors do it in dedicated hardware: the FSW's key-features section states ~1 million FFT/s (FSW-RT p.39
  §6.1; 2.4 million with the 800 MHz option, FSW-UM:2357), the FSVR samples at 128 MHz with ≥80% segment overlap,
  and our RSA507A's DPX does 843 FFTs per 19.2 ms ≈ 44 000 spectra/s (rsa.md; the 292 000 spectra/s figure
  is the RSA6000 class, DPX-P).
- **Real-time vs display-rate is an outcome of the FFT choice, not a settled conclusion.** With pocketfft — the
  dependency the repository already carries — gap-free real-time spectrum at 50 MS/s fits ~0.7–0.8 cores (≤50%
  overlap) and persistence ~1.0–1.2 cores; at 8 MS/s everything is under 0.3 cores. With the in-house scalar radix-2
  the same work needs 1.1–2.8 cores; 75% overlap exceeds one core for both. The owner picks the FFT (README,
  question 6 (a)); the UI labels a view real-time or display-rate per that choice, and the RSA's native DPX stays the
  hardware reference (Q10d).
- Recording bytes land on the server's disk. CF32 is 8 B per complex sample (computed): 1 MS/s = 480 MB/min;
  8 MS/s (LibreSDR) = 3.84 GB/min; 50 MS/s (LimeSDR) = 24 GB/min; 56 MS/s (RSA) = 26.9 GB/min. Full-rate recording
  therefore has a limit in seconds or bytes; frames the disk does not take are recorded as gaps. The write rate this
  sustains on the bench is not measured.

## 8. Design hints for Q10

- **One 2-D frame design (owner 2026-12-14).** The frame model already carries 2-D data: `Frame::y` is an `Axis` and
  "channels hold y.count rows of x.count" (doc/device_model.md), the protocol header has `y`
  (doc/protocol.md) and the codec round-trips it (ut_codec.cpp). Spectrogram = a frame whose x is the
  frequency grid and whose y is time, channels holding the rows; persistence = a frame whose x is the frequency grid
  and whose y is the level axis, channels holding the hit-count bitmap. The RSA's DPX maps onto both natively (plugin
  mode `dpx`, a "later" row since the audit: doc/plugins/rsa.md; "DPX is not offered yet",
  plugins/rsa/src/schema.cpp); the SDRs get them computed in layer 2 from the iq blocks with the RSA's algorithm
  (per-FFT cell increment, per-frame decay multiply — DPX-P, RSA-PR; our bench read-back: decay 0.5, rsa.md).
- **Tag-driven UI, one view.** The P5m waterfall (canvas, one row per frame, scrolling history, per-pixel max,
  turbo/gray/heat palettes, colour scale tied to the level axis — plan.md) is the starting point: the same
  drawing fed by server-computed 2-D frames instead of browser-stacked trace frames, so no device-specific UI code
  exists (owner rule). The view is selected by the schema, not a new tag: a derived stream is its own `Stream` entry
  (id, label, kind, channels, group — doc/device_model.md) whose frames carry `y` (a 2-D frame,
  device_model.md), which is enough for the UI to pick the 2-D renderer; IQ parameter tags (sample rate, center,
  unit) come with P8 as device_model.md already says.
- **One spectrogram/persistence implementation (proposal, owner question (b)).** Today the P5m waterfall stacks
  trace frames in the browser (webui/src/lib/waterfall.ts `resampleMax`, `colorRow`,
  WaterfallView.svelte scrolling) and a new server-side 2-D view for iq would add a second implementation. Proposal:
  move the trace waterfall to the server too — the derived-stream processor stacks received trace frames into 2-D
  frames with the same ring buffer and the same row shape as the iq spectrogram (trace rows need no FFT; the cost is
  the copy, ~µs a row), and the browser keeps only the 2-D renderer (the P5m canvas code, reused). One
  implementation for both stream kinds, persistence identical, every client benefits; the owner accepts or changes
  it. The cost of the move: the server stacks rows per device (cheap — the bitmap increment is lost in the frame
  cost, §7), and the browser-side waterfall is retired once the server path is proven (kept as fallback until then).
- **I/Q views are decimated frames, not samples.** I/Q vs time, amplitude/frequency/phase vs time: envelope frames
  with `x` in s — the zero-span frame mechanism already exists (doc/device_model.md; measurement.md's zero-span
  measurements read such frames), so these views reuse it over the whole capture. Constellation: a decimated sample
  cloud as a complex channel the browser scatter-plots. Raw IQ never crosses the wire (§7).
- **Recording and playback** are in place (above). Not there: a `ci16_le` recording (frames carry float32), more than
  one channel, and decimation before writing, which would cut the bytes 10–100×.
- **Q10a derived-stream mechanics (proposal; the owner accepts or changes it).** A server-computed spectrogram needs
  a derived stream. The computed spectrum already is one (a `<id>.spectrum` stream beside each `iq` stream, computed once
  per device and settings, watched without the raw iq); a spectrogram and a persistence view would follow it:
  - **Schema:** the server declares derived streams in the device schema it serves — one `Stream` per view
    (`iq.spectrum`, `iq.spectrogram`, `iq.persistence`; id/label/kind `trace`/channels/group per
    doc/device_model.md), marked derived (a group, or a provenance field naming the source iq stream and the
    derivation settings: RBW, span, row rate, history depth). The plugin declares none of them.
  - **Computed once per device, not per client:** the derived-stream processor (layer-2 code, invoked from the
    device's frame path, server/src/watch.cpp) runs on each raw block; the computed frame is encoded once
    and pushed to every watcher of the derived stream — the shared-encode path of watch.cpp already does
    exactly this for raw frames. Per-client settings (row rate, history) would multiply the cost by the watcher
    count: owner question (c).
  - **Watching without raw iq:** the client watches the derived stream like any stream — `device.watch` with
    `{"streams": {"iq.spectrogram": "latest"}}` (doc/protocol.md); the raw `iq` stream stays `none` (its
    default, protocol.md) and never crosses the wire. The runner starts because a watcher exists (watch count
    0→1, doc/device_model.md).
  - **Frame shape:** a spectrogram frame carries the rows since the last frame for that stream (one row = 801
    float32 = 3.2 KB at width 801); the browser scrolls and keeps history, as P5m does today. Under `latest` a slow
    client can drop rows (a newer frame replaces the unsent one, send_queue.cpp) — acceptable for a scrolling
    display (a dropped row is a missed time slice; the semantics P5m already has), and P8's real `all` queue
    (protocol.md) removes the drops when derived streams need them. A persistence frame is the whole bitmap
    (801×201 float32 = 0.64 MB, or uint8 = 0.16 MB): persistence is state, not an event, so `latest` replacing a
    stale bitmap is the correct semantics.
  - **Tag:** none is needed for view selection — the schema declares the stream and 2-D frames carry `y`
    (device_model.md); IQ parameter tags are P8's, as device_model.md already says.
  The ~41%-of-one-core cost of producing unwatched iq blocks (plan.md) is P5g engineering, not an owner
  question: the derived processor consumes blocks as they arrive, and no device acquires when nobody watches it at
  all (watch count 0, device_model.md).
- **What Q9g and Q9k need from Q10, and nothing more:**
  - Q9g (CISPR QP/AV from IQ, backlog): gap-free iq blocks with provenance — sample rate, center, unit (V or full
    scale: doc/device_model.md) — and the per-block `gap` flag (rsa.md); a layer-2 IQ processor framework
    (none exists: processor.cpp is trace-only); the decimation and envelope kernels measured above; recording for the
    offline final measurement (a 1 s dwell at 61.44 MS/s is 245 MB at CS16 / 491 MB at CF32 — emi.md says
    "61.44 MS/s x 4 B is 245 MB", which is the CS16 count at a rate the LimeSDR does not sustain; at the sustained
    50 MS/s CF32 it is 400 MB — see the report).
  - Q9k (phase noise, FM deviation, frequency estimate, SEM, spurious): iq access with the exact time base (`x` a
    Grid in s, device_model.md); phase unwrap and dφ/dt for FM (measurements.md §A "FM deviation"); FFT peak with
    parabolic interpolation for the frequency estimate (measurements.md §A "Frequency counter"); spectrum from IQ
    (step P8, plan.md) for SEM and spurious search.
  - Q10 provides exactly: the iq stream/block with provenance and gap flags, the layer-2 IQ framework, the
    server-computed spectrogram and persistence (2-D frames), the decimation/envelope kernels, recording and
    playback, and — only if the owner includes it — the demodulation base.