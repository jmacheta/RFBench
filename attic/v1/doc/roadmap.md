# Roadmap and open decisions

The current work is the [MVP plan](development/mvp_plan.md): the acquisition layer, the simulator, the tests. The
decisions taken there (D2, D3, K1, K2) freeze the server and the GUI behind `RFBENCH_SERVER` and remove the Python
client, the relay and the `sweep`, `watch` and `capture` commands. The status rows and the phase tables below keep the
history of steps 1–9a and the plan they served.

## Status

| Part | State |
| --- | --- |
| Build, checks, presets, tests | ✅ |
| CI and release workflows, run on GitHub | ❌ |
| Plugins: loading, built-in linking, ABI check, shutdown | ✅ |
| Step 1: the engine `rfb` with plugin search, logging and `rfb plugins` | ✅ (rfb plugins replaced by rfb devices) |
| Step 2a: C++ wrappers (`instrument.hpp`, `driver.hpp`), the sim spectrum driver, `rfb discover` and `rfb sweep` | ✅ (rfb discover and rfb sweep removed) |
| Step 2b: the control thread of an instrument (`InstrumentControl`): queued requests, abort, continuous sweeps for subscribers, `rfb watch` | ✅ (rfb watch removed) |
| Step 2c: the tinySA driver over the USB serial shell, serial transport library, recording and replay of sessions | ✅ |
| Step 3a: the API server `rfb serve` (session, plugins, instruments, control, `spectrum.*` without subscriptions and dry runs, which answer `unsupported`), the minimal Python client in `python/` | ✅ (server frozen, Python client removed) |
| Step 3b: `spectrum.subscribe` and `spectrum.unsubscribe` with binary trace frames, the Python client's `subscribe`, the live spectrum notebook, the Python client's test in CI | ✅ (frozen with the server; Python client removed) |
| Step 4a: the web GUI served by the engine on its API port (instrument list, control, spectrum settings with their applied values, the live trace on a 2D canvas), the link with the token that `rfb serve` prints | ✅ (frozen with the server) |
| Step 4b: remote access: `rfb serve --listen <address>` over TLS (HTTPS and WSS on one port) with a self-signed certificate made at the first start and its fingerprint printed, the token store of `rfb token create`, `list` and `revoke` with roles, the operator token for this machine only, the agent and remote client limits on control and device settings, `Host` and `Origin` checks, the limit on failed hellos, the Python client's certificate pinning, the GUI over HTTPS | ✅ (frozen with the server; Python client removed) |
| Step 5: markers (normal, delta, peak, next peak, noise) and `markers.peaks` in the engine, the marker table and peak table in the GUI, `set_markers` and `peaks` in the Python client | ✅ (GUI frozen, Python removed) |
| Step 6a: `iq.v1` in the C++ wrappers and the sim (`sim:iq`), the generic SoapySDR driver with Soapy profiles, `rfb capture` to SigMF | ✅ (rfb capture removed) |
| Step 6b: the spectrum from IQ in the engine (Hann-windowed FFTs over the sample rate, levels in dBFS), so that every `iq.v1` instrument, the SDRs among them, is a spectrum instrument in the server and the GUI, with markers | ✅ (server and GUI frozen) |
| Step 7a: `device_settings.v1` end to end: the C++ wrappers, the control thread, `settings.describe`, `settings.get` and `settings.set`, the SoapySDR driver's gains, antenna and module settings, the tinySA's LNA, spur removal and battery, the simulated instruments' settings, the Python client's methods, the GUI's Device settings panel (outputs shown without controls) | ✅ (GUI frozen, Python removed) |
| Step 7b: the generic SCPI driver's core (`Scpi`: commands, queries, the error queue or event status register, completion by polling, timeouts, aborts) over the new raw socket stream, recorded and replayed like serial sessions; the LibreVNA driver, which starts LibreVNA-GUI headless with a private configuration, with `spectrum.v1` (its analyzer) and `signal_source.v1` (its generator) as exclusive modes; `signal_source.v1` and `outputs_off` (appended to the instrument table) through the wrappers, the control thread, `source.*` and the sim's simulated generator; the output safety: the maximum output level per instrument (`rfb serve --max-output-dbm`, `safety.set`), the role rule with `remote_outputs`, outputs off when control is released or taken over, the controller's session ends, the instrument closes or the engine stops; `instrument.mode_changed`; the GUI's signal source panel and RF ON indicator, the Python client's source methods | ✅ (API and GUI frozen, Python removed) |
| Step 7c: the tinySA's generator mode as `signal_source.v1` (the analyzer and the generator exclude each other; the output is off at open, at close, with `outputs_off` and before the analyzer comes back, and goes on after frequency and level); the SoapySDR driver's `signal_source.v1` on every device with a transmit channel (a CW tone generated in the driver at an eighth of the sample rate beside the LO, its level in dBm only through the profile's `tx_full_scale_dbm`, the transmit stream only while the output is on, and no transmit setting written while it is off); `source.changed` and the outputs-off log only for instruments that have outputs; `outputs_off` for `sim:iq`; the GUI names the instrument whose live trace ended | ✅ (GUI frozen) |
| Step 8a: the virtual spectrum analyzer's stitching of wide spans in retuned segments (usable band, DC exclusion and settling as profile facts), the RBW from the FFT window length with its ENBW, the detectors peak, negative peak, sample, RMS, average, normal and auto peak (with `negative_levels` through the API), the GUI's detector choice | ✅ (GUI frozen) |
| Step 8b: the trace modes (clear write, max hold, min hold, average with a count) applied by the engine to the traces of every instrument, in the API, the GUI and Python; the GUI shows the applied RBW when it is automatic, round frequency ticks on any span and `negative_levels` as a dimmer second trace; the label `hw_long` for the 9-minute scan | ✅ (API and GUI frozen, Python removed) |
| Step 8c: no blind spot at DC: the engine raises the sample rate so that a span fits beside DC, and pairs the segments of a wider span so that each covers the other's DC exclusion; a trace after a pause drains the stream's buffered samples; the profile's `stream_latency_s` | ✅ |
| Step 9a: the host measurements on every spectrum trace: channel power with the noise floor flag, occupied bandwidth (percent and x dB), SNR, the band power marker, limit lines with pass/fail, reference traces and trace math per session, in the API, Python and the GUI (Measurements, Limit lines and Reference traces panels, the bands and lines on the plot, the difference view) | ✅ (API and GUI frozen, Python removed) |
| Everything else in this documentation | ❌ |

## Steps

Every step ends in something to run and look at on the hardware at hand, and in tests that keep it working: unit tests
against the simulated instrument in CI, and hardware tests in `tests/hardware/` run on the attached instruments, on the
[test bench](development/building_and_testing.md#test-bench) once it is wired. Effort is for one experienced developer
working full time, including tests and documentation.

### Phase 0: first light, the spectrum of real instruments on screen

| # | Content | What you see | Hardware | Effort |
| --- | --- | --- | --- | --- |
| 1 | The engine executable `rfb` in `core/rfb/`: plugin search (the installation's library directory, relative to the executable, compiled in from `CMAKE_INSTALL_LIBDIR`; the build tree has the same layout), logging, `rfb plugins` | `rfb plugins` lists the plugins and the reason for every refused module | – | 1 week |
| 2 | The instrument layer: C++ wrappers of the plugin API, the control thread, `rfb discover`, `rfb sweep <address>`; the driver of the tinySA family (`spectrum.v1` over the USB serial shell, Basic and Ultra), the sim driver; recording and replay of serial sessions, so that the driver's tests run in CI without the device | `rfb sweep tinysa:/dev/ttyACM1 --center 100e6 --span 50e6` writes the tinySA Ultra's trace with its applied settings as CSV and JSON | tinySA Ultra | 3 weeks |
| 3 | The API server (the D5 spike picks the library): session, instruments, control, `spectrum.*` with subscriptions; a minimal Python client in `python/` | the tinySA's live spectrum plotted in Jupyter | tinySA Ultra | 3 weeks |
| 4 | The GUI in `gui/` (it settles D3): instrument list, live spectrum, settings with their applied values | the tinySA's spectrum in a browser, from this machine and from another one (with TLS and tokens) | tinySA Ultra | 4 weeks |
| 5 | Markers and the peak table in the engine, the GUI and Python | a peak marker following a signal on the tinySA; delta and noise markers; the peak table | tinySA Ultra | 2 weeks |
| 6 | `iq.v1`, the generic SoapySDR driver with Soapy profiles (data) and the simplest spectrum from IQ: one FFT over the sample rate, a Hann window, levels in dBFS | the LimeSDR and the LibreSDR live in the GUI next to the tinySA, with markers | LimeSDR (LimeSuite's SoapySDR module), LibreSDR (SoapyPlutoSDR over USB or Ethernet) | 3 weeks |
| 7 | The generic SCPI driver over a raw socket, first used by the LibreVNA driver, which starts LibreVNA-GUI headless: `spectrum.v1`, `signal_source.v1`; the engine's output safety limits (step 7b: maximum level per instrument, role checks, outputs off when the controller's session ends); recording and replay of SCPI sessions for the driver's CI tests | the LibreVNA's generator, set from Python, seen by every other instrument | LibreVNA | 3 weeks |

### Phase 1: computation and measurements

| # | Content | What you see | Hardware | Effort |
| --- | --- | --- | --- | --- |
| 8 | The virtual spectrum analyzer on the thread pool: stitching wide spans, RBW and ENBW, detectors, trace modes, VBW; the SoapyRSA profile (calibrated dBm from the RSA through the generic SoapySDR driver) | a 70 MHz–6 GHz scan with the LimeSDR; the same tone at the same level on the RSA, the tinySA and the SDRs | LimeSDR, LibreSDR, RSA507A (SoapyRSA) | 5 weeks |
| 9 | Trace math, limit lines; channel power, OBW, SNR; their GUI panels and Python calls | the channel power of one tone on five instruments in one table, each with its calibration state | all | 4 weeks |
| 10 | SDR level calibration against the RSA507A, with the LibreVNA as the source; the MVP test | an SDR's calibration table; the MVP test passing on the bench | all | 3 weeks |
| 11 | Recording and replay (SigMF, traces); agent access with safety limits and dry-run | an agent asked to measure the tone near 1 GHz does it; a recording replayed as an instrument in CI | all | 4 weeks |
| 12 | The schema and the code generator (D4): it reproduces the hand-written wrappers and client bindings, then replaces them; libabigail check; the plugin SDK package | no difference between the generated and the hand-written code; a plugin built out of tree against the SDK | – | 6 weeks |

The MVP of that plan was done when one test set the LibreVNA's generator to a CW tone, split it to the RSA507A, the
tinySA Ultra, the LimeSDR and the LibreSDR, and measured its level and channel power on all four, at frequencies and levels
between the SDRs' calibration points. The RSA507A is the reference: the tinySA agrees with it within the two
instruments' `level_accuracy_db`, each SDR within 1 dB plus the RSA's accuracy, after the splitter's port imbalance,
measured once with the RSA, is corrected. The same test passes in CI against the simulated instrument.

### Phase 2: breadth

| # | Content | What you see | Hardware | Effort |
| --- | --- | --- | --- | --- |
| 13 | `s_parameters.v1` on the LibreVNA, VNA views (log magnitude, phase, Smith chart), Touchstone; scalar transmission with an SDR's TX and RX | S11 of a known load on the Smith chart; the SDR loop's transmission measured with both SDRs | LibreVNA, LimeSDR, LibreSDR | 4 weeks |
| 14 | removed with the plan change (decision D3 of the [MVP plan](development/mvp_plan.md)) | – | – | – |
| 15 | The native RSA driver in an isolated process (DPX, persistence) and the GPU backend (D9) | a persistence spectrum at 56 MS/s | RSA507A | 6 weeks |
| 16 | SCPI profiles and phase 2 measurements as hardware is at hand (an R&S FSH profile, ACP, SEM, EMC pre-compliance) | per profile and measurement | per profile | open |

### Phase 3: depth

The phase 3 measurements of the [catalog](functional/measurements.md), the SCPI server and out-of-process driver plugins.

## Risks

| Risk | Mitigation |
| --- | --- |
| Drivers are the long tail and need hardware to test | SCPI profiles as data; recorded instrument sessions replayed in tests; the simulated instrument; the test bench; contributors with their own hardware |
| The code generator for five targets (C structures and C++ wrappers, proxy and stub, client bindings) | steps 2 and 3 write the first wrappers and client by hand, and the generator of step 12 must reproduce them before it replaces them |
| The effort exceeds one developer | every step ends in something usable; phase 1 uses only the hardware at hand |
| SDR levels are not trustworthy | the calibration procedure and the `relative` state; SDR results never presented as calibrated without a table |
| Scope creep into demodulation and standards | out of scope in the [vision](vision.md#scope); plugins may add them |
| The C plugin interface is verbose to implement | C++ wrappers generated with the capability structures, so a driver author writes a C++ class ([architecture](development/architecture.md#capabilities-in-code)) |
| Vendor libraries cannot be redistributed | loaded at run time from their standard install locations, as SoapyRSA does |

## Open decisions

| # | Question | Proposal |
| --- | --- | --- |
| D1 | Name of the project | RFBench is a working name; check for conflicts before publishing |
| D2 | License | Boost Software License 1.0, as SoapyRSA; it allows commercial use of the core and of plugins |
| D3 | GUI technology | decided (frozen with the server): a web application served by the engine, TypeScript without a framework, bundled by esbuild; one code base for local and remote use, and a client of the same API as scripts |
| D4 | Schema | OpenRPC (JSON-RPC methods described with JSON Schema) as the single source, describing the client API and the capabilities, with an extension for pushed events and binary frames (or AsyncAPI for that side); a generator emits the C capability structures, their C++ wrappers and the client bindings |
| D5 | Network library and JSON | decided: Boost.Beast over Boost.Asio (header-only, through CPM) and nlohmann/json; Beast has HTTP, WebSocket client and server, and TLS on one event loop under RFBench's own license, and the spike sent a 1001-point `float32` trace at 30 Hz to 16 clients with 1 % of the loop thread |
| D6 | FFT library | decided: pocketfft's header-only C++ version (BSD-3-Clause) through CPM; FFTW is GPL |
| D7 | VISA | own clients for raw socket, VXI-11, HiSLIP and USBTMC so that LAN and USB instruments work without a VISA installation; a VISA library, when installed, for GPIB and anything else |
| D8 | drivers outside the process | run as out-of-process driver plugins in phase 3; the process protocol is the deferred design |
| D9 | GPU backend | Vulkan compute with VkFFT (MIT), which runs on every GPU vendor on Linux, Windows and, through MoltenVK, macOS; CUDA and OpenCL are the alternatives; in step 15, after the CPU pipeline meets its targets |
