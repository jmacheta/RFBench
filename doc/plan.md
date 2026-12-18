# Plan

Each step delivers one component or one part of it, ends with a commit, and passes its verification before the next step
that depends on it starts. Steps without a dependency between them may run in parallel. How a step is worked on:
[working on a step](development/working_on_a_step.md).

The reviewer reviews every step against its documents and verification, then commits it: one commit per step,
message `P<n>: <what the step delivers>`, body with the verification results.

**Status.** When a step is committed the reviewer removes it from the plan; the commit body carries a one-line summary
of what was built and what deviated from the documents, with the verification results. A deviation is allowed only when
it fixes a real problem; the reviewer checks its effect on later steps before the next step starts. A change of the
architecture goes through review rounds with a separate agent until the change plan scores at least 95/100, then the
documents are updated.

## P5t — Repository quality reviews (repeated)

A standing rule, not a step: the whole repository is reviewed for quality several times over the plan — one review of
the code (quality, agreement with plan.md and the documents, good practice) and a separate one of the documentation.
Each is a fix loop with a fresh reviewer every round. Important defects that the loop confirms (not refutes) are not
fixed on the spot: they go to the reviewer for a decision. Runs between larger steps.

## Steps

Only the steps that are not done are listed; each stands alone: what is to be built, its dependencies on other open
steps and its open questions.

### FSH network analyzer: scalar formats and trace mathematics

The scalar mode is refused on the bench and the device's measurement formats are computed by layer 2 from the complex
stream, so neither is offered; the web UI's VNA views cover every format the FSH's NAN offers, the return loss view
added. What remains: the probe of whether `TRAC:DATA?` returns the trace math result — cut short when the FSH's port
died (2026-12-18) — and, if it returns it, the `trace.math` setting and the `trace.copy_to_memory` action for the
device's math; then the FSH hardware suite run after that change. The device's calibration is still never run or
written. Needs the FSH.

### LimeSDR MIMO

Verify on the LimeSDR: the implementation — both receive channels at once as one stream with two channels — is built
and unit-tested on the fake; run `ALimeSdrMimoDeliversBothChannels` when the device is attached again and drop the
"not yet verified" marks in [soapy.md](plugins/soapy.md). Still open from this step: the full plain test run
(`ctest -LE "hardware|hardware_rf|hw_long"`) was not re-run after the last clang-tidy fixes (the soapy suite is green),
and the SoapyLMS7 chip behaviour the implementation assumes — whether the LMS7002M's RX channels share a synthesizer,
so one LO write serves both — has no source on this machine and stays unverified until the device confirms it. Two
open questions from the review: a failed stream rebuild while `rf.mimo` is toggled leaves the flag set without a
rollback, and the CS16 wire format with MIMO reads only the first buffer.

### Documentation against the code

A check of the documents against the implementation (2026-12-18) found 76 defects — 26 wrong, 32 missing, 13 stale,
5 unclear — in device_model.md, measurement.md, protocol.md, webui.md, analyzer_features.md and the plugin documents
fsh.md, rsa.md, soapy.md and librevna.md; the list, one line per defect with the document line and the code location, is
in `~/Dokumenty/strata/v2/reviews/DOCV-report.md`. Fix each one that holds when checked against the code. Not yet
checked: librevna.md lines 1–405, tinysa.md, sim.md, plugin_guide.md, TEMPLATE.md and the development documents.

### FSH remote port hangs

The FSH's SCPI server stopped answering three times on 2026-12-18 (the connection accepted, no reply, then refused;
ping still answers): once idle, once at the test fixture's reopen after a network analyzer test, once at an `INST NAN`
mode switch. No cause was found in the plugin. Untested: a close with an unread reply in the socket (the destructor's
`ABOR`), the fixture's fast close and reopen, and the firmware (V3.50). Needs the FSH.

### P5g — Data path throughput

A benchmark executable (`bench/`, not in CTest by default) drives the sim's `iq` stream, the LimeSDR's and a large trace
stream through `DeviceRunner`, the server's frame encoder, `SendQueue` and one WebSocket client, and reports MB/s,
frames/s, CPU time and allocations per frame at each stage. Targets: the path from `acquire` to the in-process consumer
sustains ≥ 112 MS/s complex float32 (~900 MB/s, twice the RSA507A's 56 MS/s) on this PC without a dropped block; the
WebSocket path sends `latest` frames without blocking the device thread, whatever the browser's speed. Means, decided
from the measurements: frame data in shared, immutable buffers (no copy between runner, server and queues), the binary
frame header and data written once per frame and shared by every client, no per-sample work in JSON, buffers reused
across frames, `iq` blocks delivered in place. The step report lists each stage's numbers before and after;
[architecture](architecture.md) and [server internals](server.md) state the buffer ownership rules. Verification: the
benchmark numbers in the step report; unit tests that a frame's data is not copied between the runner and two clients
(same buffer address); ASan/TSan.

### P5p5 — FSH front-panel remainder

The remaining FSH front-panel functions from [analyzer features](analyzer_features.md) (trace modes and count, detectors
per trace, display, limit lines, …), split further when it is started; it supersedes the survey's steps 5–6 (the other
analyzers' units and corrections, the RBW filter type and VBW), which stay unscheduled.

### P5ws-3 — Workspace: drag panels and tab groups

Drag panels to rearrange, tab groups in the tile workspace. Only when asked for.

### Q9b — Transducer chain in layer 2

Tables (antenna, cable, LISN, preamp) summed on a common grid, unit change dBµV to dBµV/m, applied to a raw trace,
checked against the FSH's own transducer. Research: [EMI](research/emi.md) and [measurements](research/measurements.md).

### Q9e — EMI scan on peak

Scan table (ranges, step, RBW, preview detector), standard limit lines (CISPR 32 A/B, CISPR 11, FCC 15), peak search
with margin, suspect list, report (JSON, CSV, HTML) on traces the devices already deliver. Depends on Q9b; uses the
tile export. Open question: the limit and report file formats — our own JSON/CSV or an import of vendor files (R&S `.abslim`,
`.rellim`, Keysight `.lim`/CSV) — is undecided. Open question: which standard sets come first (CISPR 32 class B and FCC
15 conducted and radiated, or CISPR 11/25 too); the limit tables would be encoded from the standard text, which the
owner must have or accept from memory (unverified in the research).

### Q9g — EMI final measurement from IQ

Qp, CISPR-AV, RMS-AV from IQ in the server (CISPR filters, charge/discharge/meter model), parallel channels from one IQ
capture; checked against the FSH K43. Depends on Q10 (the IQ stream) and Q9e. Open question: EMI depth — is a
pre-compliance scan (peak preview, suspects, final values with the QP/AV of the FSH K43, or computed by us) enough, or
must the server compute CISPR QP and RMS-average itself from IQ (needs a pulse-generator calibration and still gives no
compliance claim)? The step runs only if a QP result from SDR or RSA data is wanted.

### Q9h — FSH receiver mode (K43)

The FSH receiver mode as the final-measurement source: dwell, Qp and Av from the device; plus an FSH-vs-server
comparison table. Depends on Q9e and Q7l (FSH other modes). Open question: whether the final measurement runs in the FSH
(K43) or in the server — should the server drive the FSH in receiver mode (native QP, needs plugin control during a
scan) as the reference, with the SDR/RSA path later as the cross-check?

### Q9l — LISN control and EMI hardware

LISN control plugin (phase switch), ambient subtraction as memory trace compare, overload flag per device. Depends on
the owner's choice of hardware. The bench has no other equipment (no LISN, pulse generator, antenna factor file): a
function that needs it is built and marked unverified in its document.

### Q9j — Port extension and de-embedding

Port extension, de-embedding/embedding with Touchstone, auto extension. Depends on Q8.

### Q9k — Phase noise, SEM and spurious

Phase noise, FM deviation, frequency estimate from IQ, SEM and spurious search with a mask table. Depends on Q10; it
needs devices that can sweep several ranges.

### Q10 — IQ mode, views and recording

IQ mode for the SDRs: research what a real-time analyzer offers, then views (I/Q vs time, constellation, spectrogram,
demodulation), IQ recording and playback, and the RSA's DPX spectrum and spectrogram — one design for the spectrogram and
persistence views — and the RSA when it can be attached. The export step delivers no recording: there is no
recording yet — IQ recording and playback are this step's. The RSA probe sources are in
`~/Dokumenty/strata/rsa_probes/`, their logs in `~/Dokumenty/strata/agents`. Last but one.

### Q8 — VNA calibration with the LibreCAL

A LibreCAL plugin (USB serial: its stored coefficients, the standard switch), SOLT one- and two-port from raw data;
LibreVNA first. Checked against the device's own calibration. The FSH's factory correction is real and usable as a
ratio, so the FSH's network-analyzer mode needs no server correction on the bench unit.

### Q7b — tinySA generator

`modulation` (AM, NFM, WFM, Ultra FM/burst), generator frequency sweep, `levelchange` (the level sweep delta), high
output, calibration output (`caloutput`, an owner decision); scripted tests only, the bench rules of
[hardware bench](development/hardware_bench.md) (generator levels, output off at the end).

### Q7c — tinySA measurement results

The `measure` family and `channel`: results as read-only values (harmonics, OIP3, phase noise, SNR, −3 dB width, OBW,
AM/FM depth, THD, channel power, noise figure); an advanced test against layer 2. The tinySA `direct` mode (an Ultra
spur/high-band mode) stays unimplemented, its purpose unverified.

### Q7g — SDR transmit

A CW and modulated generator with full control on the LimeSDR and the LibreSDR; tests transmit only under a cabled setup
name of `RFBENCH_RF_SETUP`. Blocked by the receive-only bench rule until the owner decides.

### SDR absolute level

A measured gain table per frequency and gain for the LimeSDR and the LibreSDR, so a front panel reads dBm; an owner
decision. The LibreSDR's `calib_mode`/`ensm_mode` attributes are unverified (no source on this machine) — an open
question.

### LibreVNA sync and compound devices

Multi-device sync, external trigger, several LibreVNAs as one compound device and the four stages: a separate step that
needs two units.

### LibreVNA trace mode and average progress

The VNA's `trace[n].mode` stays unimplemented, and the device's average progress read-back (`AVGLEVel`) is not read;
`trace[1].average_count` is the plugin's own count (the device does not average).

### RSA IF stream

The `IFSTREAM_*` API (a rare use); no step yet.

### Q7l — FSH other modes

Cable and antenna measurement / distance to fault (`CALC:DTF:*`, `CALC:TRAC:CABL:*`, `INP:ANT:*`), the interference
analyzer (K15/K16: C/N, C/I, maps, geographic data), scan lists (list mode, SEM).

### P8 — Spectrum from IQ in layer 2

The spectrum from IQ frames computed in layer 2; the soapy plugin delivers the IQ streams and computes its trace
plugin-side. The step also delivers the `all` delivery mode (until then the server treats `all` as `latest`) and the IQ
and sample-rate tags: the IQ stream's center frequency and sample rate, and the SDR receiver controls, carry no tags
until then.

### P10b — Process host

`rfb-plugin-host` loads one plugin module in a process of its own per device, runs its discovery, open and device there,
and speaks the protocol to the server; used for vendor libraries (Tektronix RSA) that may hang or allow one connection
per process. Plugin code does not change; the `rsa` plugin moves into it unchanged.

### P11 — Relay

A plugin `remote` presents the devices of another RFBench server as local ones.

### P12 — Windows build

Build RFBench on Windows.

### Final — formatting and lint

clang-format, cmake-format, cspell, clang-tidy over the whole tree; a CI lint job. It runs after every other step.

## Open gaps

- The FSH rejects an out-of-range number (no recording of its answers to clamped commands); the other plugins coerce to
  the limit. The tinySA's window, attenuation, `sweep_time` and `display_range` coercions have no recorded test.
- A schema's `.select` choices stay the open's until the next schema rebuild (`Device::read` has no sink to report a
  schema change).
- A close during the first acquire's stream setup takes up to ~2 s.
- Workspace: a preset replaces a mixed tab's tiles; no tab rename; no way to clear a saved default.
- The LimeSDR wide-window seam hardware test is flaky on the bench.
- The FSH's `device.max_input_level` (it follows the attenuation) is not yet seen on the hardware.
- The FSH power meter (`CALC:PMET:*`, `PMET:*`) needs a power sensor the bench does not have.