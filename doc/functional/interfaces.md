# Interfaces

The engine has one API. The GUI, the Python client, the command line and the agent tools are clients of it, and none of
them reaches the engine any other way.

## API

- Requests and replies are JSON-RPC 2.0 over a WebSocket; streamed traces and IQ blocks travel as binary frames that
  carry their own header. The messages are listed in the [client API](api.md).
- One machine-readable schema (OpenRPC, [D4](../roadmap.md#open-decisions)) describes every method, setting, result and
  event. The Python client, the agent tools and the API reference are generated from it, so they cannot drift apart.
- Errors are JSON-RPC error objects with a code from a fixed set ([errors](api.md#errors)) and the details in `data`.
- The API has a semantic version. A client states the major version it speaks at connection; within a major version,
  methods and fields are only added.
- Events (a new trace, a mode switch, control taken over, an overload) are pushed to subscribed clients.
- Every connection presents a token, and every token carries a role: `operator`, `script` or `agent`. The engine writes
  an operator token to a file only the user can read, next to the port it listens on, in the user's runtime directory;
  local clients read it from there with no configuration, and a second `rfb` started by the same user finds the running
  engine the same way. That token works only for clients on the engine's machine: a client counts as one when its
  address is the address it connected to (the loopback address, or the machine's own network address), and every other
  client is remote, which the logs and `control.changed` say.
- The GUI receives its token in the link that `rfb serve` prints (`http://127.0.0.1:<port>/#token=<token>`): the token is
  in the fragment, which the browser never sends, and the GUI keeps it in the tab's session storage and removes it from
  the address bar.
- An operator issues tokens for other machines and roles with `rfb token create --role <role> [--label <label>]`, which
  prints the token once and, while the engine listens on the network, the GUI's link with it
  (`https://<host>:<port>/#token=<token>`) and the certificate's fingerprint. `rfb token list` shows the labels and
  roles, and `rfb token revoke <label>` revokes one at once. The token store (`$XDG_CONFIG_HOME/rfbench/tokens.json`, or
  `~/.config/rfbench/tokens.json`) is readable by the user only and keeps each token's SHA-256 hash, label and role, never
  the token; the engine refuses a store that others may change.
- On one machine the engine listens on the loopback interface only. `rfb serve --listen <address>` listens on another
  address (`0.0.0.0` for every interface), and only with TLS, which `--tls` also turns on for a loopback address. HTTPS
  and WSS share the port. The certificate is self-signed, with an ECDSA P-256 key, valid for ten years and named for
  `localhost`, the loopback addresses, the host name (also with `.local`) and the listening address; the engine makes it at the first start
  in `$XDG_CONFIG_HOME/rfbench` (`certificate.pem`, and `key.pem` readable by the user only) and keeps it, so that its
  fingerprint stays the same. `rfb serve` prints the certificate's SHA-256 fingerprint and writes it to the engine file.
  The Python client and the desktop window pin it by that fingerprint; a plain browser on another machine reaches the
  engine through an SSH tunnel to its loopback port, or after the user accepts the browser's warning about the
  certificate, or installs it as trusted, comparing its fingerprint with the printed one.
- The engine accepts browser connections only from its own origin, and HTTP and WebSocket requests only when their
  `Host` names the engine (`localhost`, a loopback address, the host name, also with `.local`, or the address connected to), so that a page
  whose name resolves to the engine's address cannot reach it. After 5 tokens that are not valid from one address, the
  engine refuses `session.hello` from it until a minute after the last one.
- Trace streams fit an ordinary LAN ([bandwidth budget](remote_instruments.md#the-bandwidth-budget)), so a GUI on
  another machine works over one. A client may take IQ as blocks or subscribe to a continuous stream; the engine refuses
  a stream rate that the client's connection has not been able to carry and reports the gaps it dropped.
- Device settings and plugin measurements outside the schema are reached through generic calls driven by their
  descriptors ([plugins](../development/architecture.md#plugins)).

## GUI

The GUI is a web application served by the engine at `http://127.0.0.1:<port>/`, the API's port. It offers, step by step
([roadmap](../roadmap.md)):

- an instrument list with discovery, connection state, control and the calibration state of each instrument;
- spectrum views with up to six traces per view, several views and several instruments side by side;
- spectrogram and waterfall, persistence spectrum (the instrument's DPX, or computed from IQ), markers and the peak
  table, limit lines with pass/fail, trace math against stored reference traces;
- a measurement panel per measurement of the [catalog](measurements.md);
- VNA views (log magnitude, phase, Smith chart, polar, group delay, TDR);
- recording, replay of recordings, and export;
- for each action, the equivalent Python call, so that a session in the GUI turns into a script.

## Performance targets

| Target | Value |
| --- | --- |
| Trace points | up to 100 001 per trace; a stitched scan up to 1 000 001 |
| GUI update | 30 traces per second of 10 001 points per view, on a laptop with integrated graphics |
| Setting change through the API, without the instrument's own time | below 10 ms on one machine |
| Engine start to discovered instruments | below 3 s, without the instruments' own connection time |
| Virtual spectrum analyzer on the CPU | 56 MS/s IQ, FFT with 75 % overlap, without gaps, on four cores of a laptop CPU |
| Persistence spectrum with a GPU | 50 000 spectra per second at 56 MS/s |

## Python

The Python package is the way to automate RFBench: test sequences are Python scripts, and RFBench has no sequencer of
its own. The package wraps the generated client with:

- instruments and capabilities as objects (`sa = rfb.connect("lab").instrument("FSV-101234")`,
  `sa.spectrum.configure(center_hz=2.44e9, span_hz=100e6)`);
- results as NumPy arrays (xarray with the settings as attributes);
- measurement calls returning typed results (`sa.measure.channel_power(center_hz=..., bandwidth_hz=...)`);
- context managers that reserve an instrument for a test and release it;
- pytest helpers: a fixture that connects to an engine or starts one with the simulated instrument.

## Command line

`rfb` runs the engine (`rfb serve`), lists instruments, reads and changes settings, runs a measurement and writes its
result as JSON or CSV, records and replays. It covers one-off tasks and shell scripts; anything longer is a Python
script.

## AI agents

The engine offers its API to agents as MCP tools, generated from the same schema and restricted to what an agent
should use. `rfb mcp` serves them over stdio to a local agent and over streamable HTTP to a remote one, both with an
`agent` token:

- semantic tools: `list_instruments`, `describe_instrument`, `configure_spectrum`, `measure_channel_power`,
  `find_peaks`, `run_limit_test`, `get_trace_summary`, `render_plot`;
- compact results: a trace is summarized (peaks, noise floor, flags, applied settings) and the full data is a
  reference the agent can fetch or save; `render_plot` returns an image for models that read images;
- every reply says what the instrument applied and the calibration state, so the agent knows that its 1 kHz RBW became
  1.2 kHz or that a level is in dBFS;
- the raw command tool is off unless the operator enables it for an instrument;
- a dry-run mode that validates a configuration against the instrument's ranges and the safety limits without applying
  it, and the simulated instrument for developing and testing agents.

## SCPI server

The engine can also listen as a SCPI instrument (raw socket, VXI-11), mapping a common spectrum analyzer dialect to
the API. Existing LabVIEW, TestStand or PyVISA scripts can then drive any supported instrument, an SDR included, as if
it were a swept analyzer. This is a later phase ([roadmap](../roadmap.md)).

## Safety

The engine enforces, for every client:

- per instrument: the maximum expected input level, which sets a floor for the attenuation, and the maximum output
  level of every generator, tracking generator and VNA port;
- outputs and raw commands depend on the role of the client's token;
- raw commands are parsed before they are sent: compound commands are split at `;`, headers are expanded to their long
  form and compared without case. Agents and remote clients may send only commands on the instrument's allow-list; local
  operators may send any command except those on the deny-list: commands that change or erase calibration, reset to
  factory state, update firmware, or run an alignment where it harms the measurement (on Linux, the RSA's
  `ALIGN_RunAlignment` shifts every level by several dB until the USB cable is replugged); command shells that are not
  SCPI (tinySA, NanoVNA) have allow- and deny-lists of their own;
- outputs (generators, TG, SDR TX) go off when the controlling client's session ends, it releases control or another
  client takes it, the instrument closes or the engine stops;
- an operator setting per instrument, `remote_outputs`, decides whether `agent` and remote clients may switch outputs on
  at all: without it they may switch a source's output off but not on, and remote clients change no device setting that
  is an output; `agent` tokens allow no device settings yet.

The maximum output level of an instrument is −10 dBm until an operator sets another one, for every instrument with
`rfb serve --max-output-dbm <dBm>` and for one with `safety.set` ([API](api.md#signal-source-and-device-settings));
`rfb serve --remote-outputs` sets `remote_outputs` for every instrument. The engine checks every source configure against
the limit before the driver sees it: a level above it is refused, and so is switching the output on at a level above it
that the request leaves as it is.

## Data formats

| Data | Format |
| --- | --- |
| IQ recordings | SigMF (data file and JSON metadata) |
| S-parameters | Touchstone (.s1p, .s2p, ...) |
| Traces and measurement results | JSON metadata with CSV, or HDF5 for long recordings, with the result metadata described in [instruments](instruments.md#results) |
| Calibration and factor tables | CSV with a JSON header |
| Sessions (instrument setups, views) | JSON |
| Reports | HTML, from a Python template |
