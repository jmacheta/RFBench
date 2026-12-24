# Protocol

The server speaks one protocol to the web UI (and later to other servers). It runs over a WebSocket at `ws://<host>:<port>/ws`;
the same HTTP server serves the web UI's files at `/`. Text messages are JSON; frames of measured data are binary messages.

Protocol version: `2`. Fields not described here are ignored by both sides.

## HTTP

The same port answers plain HTTP: `GET /` serves the web UI's files from its directory, directory listing is off, and a
path that is no file of that directory is not served — 404 for a missing file, 403 for a directory. `GET /ws` with a
WebSocket upgrade opens the protocol's connection. `GET /recordings/<name>.sigmf-data` and `.sigmf-meta` download the
files of an [IQ recording](#iq-recordings) as attachments; any other name under `/recordings/` is 404. The server has no
other endpoint.

## Text messages

Request (client → server): `{"id": 7, "method": "device.write", "params": {...}}`; `id` is a client-chosen integer.
Response: `{"id": 7, "result": {...}}` or `{"id": 7, "error": {"code": "busy", "message": "...", "target": "rbw"}}`.
Event (server → client): `{"event": "device.values", "params": {...}}`.

Error `code`s are the device model's `Code` names plus `no_such_device`, `bad_request`. `target` is `Error::id`, present only when the error names one. A text message that is not valid JSON, that is no JSON object, or that lacks `id` or `method` — or whose `method` is no string — gets error `bad_request` with `id`
null; a `params` that is no object reads as absent; a method the server does not have gets `bad_request`. Times are ISO 8601 UTC with microseconds: `2026-12-08T19:10:00.123456Z`. In `device.write`, an unknown id or a value
that does not convert to the parameter's type is a result with outcome `rejected`; an integer JSON number is accepted for a
`real` parameter. An error means the
call was not carried out; a write entry the device refused is not an error but a result with `outcome` `rejected`.

`hello` is the first request of a connection; any other request before it gets `bad_request`.

### Methods

| Method | Params | Result |
| --- | --- | --- |
| `hello` | `{"client": "webui", "protocol": 2}` | `{"server": "rfbench <version>", "protocol": 2, "client": "c1", "plugins": ["tinysa", ...]}` |
| `devices.discover` | `{}` | `{"devices": [{"address", "label", "serial", "in_use", "open": bool, "role"?}]}`; `role` is `calibration_module` for a module a VNA is calibrated with and absent otherwise |
| `devices.list` | `{}` | `{"devices": [{"device", "address", "label", "serial"}]}` (open devices; `serial` the text `devices.discover` gave, empty when none); both lists are sorted by plugin (the address up to `:`), then `label`, then `address`) |
| `device.open` | `{"address"}` | `{"device": "<device id>"}`; opening an open address, or another address of a device with the same plugin and serial, returns its id |
| `device.close` | `{"device"}` | `{}`; the watchers get `device.closed` |
| `device.watch` | `{"device", "streams": {stream id: "latest" \| "all" \| "none"}}` (`streams` optional) | `{}`; then events `device.schema`, `device.values` (all values), frames; watching again changes the choice |
| `device.unwatch` | `{"device"}` | `{}` |
| `device.read` | `{"device", "ids": [], "refresh": bool}` | `{"values": {id: value}}`; empty `ids`: all. `refresh: true` reads the device; every other read is answered from the server's cache, which holds the values the watchers have heard (a value it does not hold, such as a large table, needs `refresh`) |
| `device.write` | `{"device", "changes": [[id, value], ...]}` | `{"results": [{"id", "outcome", "value", "message"}], "changed": {id: value}, "settings_sequence": n}` |
| `device.run` | `{"device", "action", "arguments": {id: value}}` | `{"operation": "<id>"}` |
| `operation.cancel` | `{"operation"}` | `{}`; any client may cancel an operation |
| `calibration.detect` | `{"device", "ecal", "ports", "stimulus_dbm", "allow_unstable"}` (all but `device` and `ecal` optional; [Calibration](#calibration)) | `{"operation": "<id>"}` |
| `calibration.run` | as `calibration.detect`, and `"set"` | `{"operation": "<id>"}` |
| `calibration.clear` | `{"device"}` | `{}`; the VNA's frames are raw again |
| `calibration.save` | `{"device"}` | `{"file": "<base64>"}`; also kept by the server for the VNA's serial |
| `calibration.load` | `{"device", "file": "<base64>", "force": bool}` (`file` and `force` optional) | `{"calibration": "<label>"}` |
| `calibration.manual.start` | `{"device", "ports": [1, 2], "kits": ["<name>", "<name>"]}` (`kits` optional, one per port, empty: ideal; [Manual calibration](#manual-calibration)) | `{}` |
| `calibration.manual.measure` | `{"device", "step"}` | `{"operation": "<id>"}` |
| `calibration.manual.solve` | `{"device"}` | `{"calibration": "<label>"}` |
| `calibration.manual.abandon` | `{"device"}` | `{}` |
| `calibration.level.run` | `{"device", "name", "generator", "loss_db" \| "loss" \| "loss_s2p", "start_hz", "stop_hz", "points", "max_points", "gain", "gain_points", "max_gain_points", "level_dbm", "settle_ms", "check"}` ([Level calibration](#level-calibration)) | `{"operation": "<id>"}` |
| `calibration.level.continue` | `{"device", "operation", "level_dbm"?}` | `{}` |
| `calibration.level.list` | `{"device"}` | `{"calibrations": [<summary>], "active": "<name>" \| null}` |
| `calibration.level.load` | `{"device", "name"}` | `<summary>` |
| `calibration.level.clear` | `{"device"}` | `{}` |
| `calibration.level.rename` | `{"device", "name", "to"}` | `{}` |
| `calibration.level.delete` | `{"device", "name"}` | `{}` |
| `calibration.level.export` | `{"device", "name"}` | `{"file": "<base64>"}` |
| `calibration.level.import` | `{"device", "name", "file": "<base64>"}` | `<summary>` |
| `calibration.kit.list` | `{}` | `{"kits": [<kit>]}` ([Kits](#kits)) |
| `calibration.kit.save` | `{"kit": <kit>}` | `{}`; a kit of the same name is replaced |
| `calibration.kit.delete` | `{"name"}` | `{}` |
| `measure.set` | `{"device", "stream", "traces": [...], "trace_mode", "average_count", "excursion", "markers": [...], "memory_math", "measurement", "limits": [...], "smoothing", "time_domain", "delay_aperture", "delay_aperture_unit", "ripple": [...], "stop_on_fail", "transducers": [...], "port_extension", "fixtures": [...], "spectrum", "iq_view"}` ([Layer 2](#layer-2)) | `{"markers": [...]}`, the effective marker list with the chain rule applied ([Layer 2](#layer-2)) |
| `measure.reset` | `{"device", "stream"}` | `{}`; restarts the client's average or hold of that stream, of every trace |
| `measure.store` | `{"device", "stream", "slot", "trace"}` | `{"file": "<base64>"}`; stores the last frame layer 2 processed for the client on that stream into the slot and answers with the slot's file ([Layer 2](#layer-2)) |
| `measure.clear` | `{"device", "stream", "slot"}` | `{}`; empties the slot |
| `measure.save` | `{"device", "stream", "slot"}` | `{"file": "<base64>"}`; the slot's frame as one binary frame message, with its trace mode and trace number in `measure` |
| `measure.load` | `{"device", "stream", "slot", "file": "<base64>"}` | `{"file": "<base64>"}`; parses the file, checks it fits the stream, stores it into the slot and answers with the stored frame's file; refused with the reason when the file is malformed or does not fit |
| `measure.limit.import` | `{"device", "stream", "file": "<base64>"}` | `{"limits": [...]}`; parses the file — JSON (one line object or an array of them) or CSV, sniffed by the first non-blank byte (`{` or `[` is JSON, any other CSV) — merges its lines into the client's settings of the stream (a line whose id is held replaces it, the rest append), checks them and answers with the effective list ([Limit files](#limit-files)) |
| `measure.limit.export` | `{"device", "stream", "id", "format"}` | `{"file": "<base64>"}`; the line `id` as JSON (its `measure.set` limit object) or CSV (`format`, `json` the default, or `csv`) ([Limit files](#limit-files)) |
| `measure.ripple.import` | `{"device", "stream", "file": "<base64>"}` | `{"ripple": [...]}`; parses the file — JSON (one table object or an array of them) or CSV, sniffed by the first non-blank byte (`{` or `[` is JSON, any other CSV) — merges its tables into the client's settings of the stream (a table whose id is held replaces it, the rest append), checks them and answers with the effective list ([Ripple files](#ripple-files)) |
| `measure.ripple.export` | `{"device", "stream", "id", "format"}` | `{"file": "<base64>"}`; the table `id` as JSON (its `measure.set` ripple object) or CSV (`format`, `json` the default, or `csv`) ([Ripple files](#ripple-files)) |
| `measure.transducer.import` | `{"device", "stream", "file": "<base64>"}` | `{"transducers": [...]}`; parses the file (JSON or CSV), merges its factors into the client's chain of the stream by name, checks it and answers with the effective chain ([Transducer files](#transducer-files)) |
| `measure.fixture.import` | `{"device", "stream", "port", "name", "file": "<base64>"}` | `{"fixtures": [...]}`; parses a Touchstone two-port file into a fixture of port 1 or 2, checks the list and answers with the effective one ([Fixture files](#fixture-files)) |
| `measure.extension.auto` | `{"device", "stream", "port"}` | `{"delay", "loss", "loss_hz", "dc_loss", "max_delay"}`: the [auto extension](measurement.md#port-extension-and-fixtures) of the port from the device's last frame; `max_delay` is the alias-free limit of the delay in s. It changes nothing |
| `measure.transducer.export` | `{"device", "stream", "name", "format"}` | `{"file": "<base64>"}`; the factor `name` as JSON (its `measure.set` object) or CSV (`format`, `json` the default, or `csv`) |
| `record.start` | `{"device", "stream"?, "seconds"?, "bytes"?}` | `{"name": "<recording>"}` ([IQ recordings](#iq-recordings)) |
| `record.stop` | `{"device"}` | `{}`; also `{}` when nothing is being recorded |
| `recordings.list` | `{}` | `{"recordings": [...]}` ([IQ recordings](#iq-recordings)) |
| `recordings.delete` | `{"name"}` | `{}`; removes both files of a recording |

A device id is `<plugin>_<serial>`: the plugin's name and the serial of the device's `devices.discover` entry, with
every character of the serial outside `[A-Za-z0-9_-]` as `-`, so an id is safe in links and URLs (`fsh_55030`). A device
discovery gave no serial gets `<plugin>_<n>` from a per-plugin counter from 1, and an id another open device holds gets
`_2`, `_3`. A device's serial is the one `devices.discover` gave for its address, whether or not a round ran before the
open: for an address no round listed, the server asks the plugin's discovery about that address first, and remembers
every address's serial for the run. The id is final when `device.open` starts, so `device.log`
carries it from the first event (`device.opening` names the device by its address). Closing and reopening a device
gives its id back, with or without a serial (the server remembers the id of each address). An open of a device whose close is still running waits for it, so the watchers hear
that `device.closed` before the answer of the new open, and one id never has two live devices.
A client id (`c1`, `c2`, ...) is assigned when the WebSocket connection is accepted; `hello` returns it and names it in the server log.

A client silent for 5 s gets a WebSocket ping, and one that answers none of six (about 35 s) is disconnected, which
ends its watches and cancels its running calibration. Browsers and most libraries answer pings by themselves. A send that makes no progress for
10 s ends the connection too, as the pings of a client that stopped reading wait behind it: during a stream that fills
the connection, it ends after about 27 s (26.6 s measured over localhost). A stream so slow that it fills
the send buffers only shortly before the sixth ping can add up to 20 s to the 35 s. A client that reads slowly stays
connected while it takes some data every 10 s.

- Opening does not watch. A device stays open until a `device.close` by any client, a `disconnected` error, or server
  exit.
- There is no owner: every client may write, run, record, calibrate and close an open device. Writes are carried out one
  after another and the last one wins; every watcher gets the changes. One operation or calibration runs at a time
  (`busy`).
- A `calibration.level.run` makes both devices `busy` for everyone.
- `operation.progress` and `operation.done` go to the client that started the operation.
- Operation ids are strings assigned by the server (`o1`, `o2`, ...), unique per server.

### Refusals

Every method but `hello`, `devices.discover`, `devices.list`, `device.open`, `operation.cancel`, `recordings.list` and `recordings.delete` reads a `device`; one
that is missing or no string is `bad_request`. A device that is not open — or still opening — answers `no_such_device`.

| Method | Refusals beyond that |
| --- | --- |
| `hello` | `unsupported` when the `protocol` is present and no integer 2 |
| `device.open` | `bad_request` "there is no address" when the address is missing or no string; the address's parse error, `invalid_argument`; `invalid_argument` "there is no plugin named X"; the open's own error when `Driver::open` fails |
| `device.watch` | `bad_request` when `streams` is no object, a mode of it is no string, or a mode is outside `latest`, `all` and `none` |
| `device.read` | `bad_request` when `ids` is no array or an entry of it is no string; the read's own error when the read reaches the device |
| `device.write` | `bad_request` when `changes` is no array or an entry of it is no `[id, value]` pair; the write's own error when the write reaches the device; after an error that reached the device (not `disconnected`), every watcher gets `device.values` with all values, read again, before the answer |
| `device.run` | `bad_request` when `action` is missing or no string or `arguments` is no object; an argument that does not convert answers `invalid_argument` with the conversion's message and no `target` (the error's id is empty) |
| `operation.cancel` | `bad_request` when `operation` is missing, no string or unknown; `no_such_device` when the operation's device is gone |
| `calibration.*` | `unsupported` when `device` is no network analyzer in its current mode or `ecal` no calibration module; `busy` when a calibration uses a device |
| `calibration.detect`, `calibration.run` | `bad_request` when `ecal` is missing or a field is malformed |
| `calibration.detect`, `calibration.run` | `busy` while a manual calibration of the VNA is under way |
| `calibration.manual.start` | `busy` while a manual calibration is under way; `bad_request` when `ports` is no list of different VNA ports, or there is no kit of that name; `unsupported` when the VNA measures no set of S-parameters of the ports; `io_error` for a damaged kits file |
| `calibration.manual.measure` | `bad_request` without a manual calibration or for an unknown `step`; `busy` while a step is measured |
| `calibration.manual.solve` | `bad_request` without a manual calibration or with a step not measured; `device_error` when a port does not see its standards or the sweeps give no solution (the calibration stays open) |
| `calibration.manual.abandon` | `bad_request` without a manual calibration |
| `calibration.kit.save`, `delete` | `bad_request` for a kit that is malformed or (delete) unknown; `io_error` when the kits file is damaged or cannot be written |
| `device.write` | `busy` for a setting a manual calibration holds |
| `calibration.level.*` | `unsupported` when `device` is no such receiver or `generator` no generator; `busy` while a calibration uses a device; `bad_request` for a malformed field, no loss, a level above the limit, an unknown or damaged file, a `continue` nothing waits for |
| `calibration.save` | `bad_request` when there is no calibration; `io_error` when the server cannot keep its copy |
| `calibration.load` | `bad_request` when there is no saved calibration, the file is larger than 16 MiB, is no calibration, is damaged, has no solution, or belongs to another VNA without `force` |
| `device.write`, `device.run`, `device.close` | `busy` while a calibration uses the device |
| `measure.set`, `measure.reset` | `bad_request` when `stream` names no trace stream of the device; `measure.set` also refuses malformed layer-2 settings ([Layer 2](#layer-2)) |
| `measure.store`, `measure.clear`, `measure.save`, `measure.load` | `bad_request` when `stream` names no trace stream of the device or `slot` is no `MEM1`–`MEM4`; the file and slot refusals ([Memory slots](#memory-slots)) |
| `measure.limit.import`, `measure.limit.export` | `bad_request` when `stream` names no trace stream of the device; the file, size and line refusals ([Limit files](#limit-files)); the export also refuses `id is not a string`, `the stream has no limit line <id>` and `format is not json or csv` |
| `measure.ripple.import`, `measure.ripple.export` | `bad_request` when `stream` names no trace stream of the device; the file, size and table refusals ([Ripple files](#ripple-files)); the export also refuses `id is not a string`, `the stream has no ripple table <id>` and `format is not json or csv` |
| `measure.transducer.import`, `measure.transducer.export` | `bad_request` when `stream` names no trace stream of the device; `transducers do not apply to an S-parameter stream`; the file, size and factor refusals ([Transducer files](#transducer-files)); the export also refuses `the stream has no transducer <name>` and `format is not json or csv` |
| `measure.fixture.import`, `measure.extension.auto` | `bad_request` when `stream` names no trace stream of the device; `port extension and fixtures apply only to an S-parameter stream`; `port is not 1 or 2`; the import also refuses `name is not a non-empty string`, `the file is too large`, a parser's `line <n>: …` and a list that breaks a rule; the auto extension `no frame yet` and the fit's reason |
| `record.start` | `busy` while the device records; `bad_request` when both `seconds` and `bytes` are given or one is no positive number (`bytes` at least 8); `unsupported` when the device delivers no IQ stream; `io_error` when the files cannot be created or the free disk space is less than the limit and the reserve |
| `recordings.delete` | `bad_request` when there is no recording of the name; `busy` while it is recorded or open as a device; `io_error` when a file cannot be removed |

### Events

| Event | Params |
| --- | --- |
| `device.schema` | `{"device", "schema": <schema>}` — whole schema, after watch and after every schema change |
| `device.values` | `{"device", "values": {id: value}, "settings_sequence": n}` — changed values only, except right after `device.schema` and after a failed write |
| `device.busy` | `{"device", "busy": bool, "until": "<ISO 8601 UTC>" or null (null while busy: waiting for an external event), "note"}` |
| `device.opening` | `{"address", "until": ISO 8601 or null, "fraction", "note"}` — to the clients that asked to open, while `Driver::open` runs |
| `device.unresponsive` | `{"device", "since": "<ISO 8601 UTC>" or null (null: responsive again)}` |
| `device.recording` | `{"device", "name", "active", "bytes", "seconds", "gaps", "reason", "limit_seconds" or "limit_bytes"}` — to the watchers: when a recording starts, every 500 ms, when it ends (`active` false, `reason` says why), and to a client that starts watching a recording device |
| `device.closed` | `{"device", "reason": error object, or null for the client that asked for the close and when the server exits; the other watchers of a closed device get `cancelled`, "closed by another client"}` |
| `device.log` | `{"device", "level", "message"}` — levels `debug` and above; `trace` stays in the server log |
| `operation.progress` | `{"operation", "fraction" (null when unknown), "note"}` |
| `device.progress` | `{"device", "fraction" (null when unknown), "note"}` — sweep progress reported by `acquire` |
| `calibration.manual` | `{"device", "session": {"ports", "kits", "steps": [{"step", "standard", "ports", "done"}]} \| null, "reason"?}` ([Manual calibration](#manual-calibration)) |
| `calibration.level` | `{"device", "calibration", "streams"}` ([Level calibration](#level-calibration)) |
| `calibration.level.prompt` | `{"operation", "frequency_hz", "level_dbm", "output"}` ([Level calibration](#level-calibration)) |
| `operation.done` | `{"operation", "result": {id: value}}` or `{"operation", "error": {...}}`; a calibration's may carry `restore_problem` beside either ([Calibration](#calibration)) |

## IQ recordings

The server records the IQ stream of a device as the plugin delivers it, whatever its clients watch, into two
[SigMF](https://sigmf.org) files in its data directory: `<name>.sigmf-data` (`cf32_le`) and `<name>.sigmf-meta`. A
stream of several channels is recorded whole, time-aligned: `core:num_channels` and the samples interleaved (channel 1,
channel 2, ... of one instant, then the next); `rfbench:channels` is `[{"label"}]` by channel, and each channel's antenna
and gains are in the captures' `rfbench:settings`. Sample indices, the limits and the gaps count instants; `bytes`
counts all channels. The server chooses the name, `<serial or device id>_<yyyymmdd-hhmmss>` in UTC. A device records one
stream at a time, `stream` or its first IQ stream.

A recording has a limit: `seconds` or `bytes` of data, 10 s without either. It ends at the limit, on `record.stop`, when
the device closes or its mode has no IQ stream any more, when the free disk space reaches the reserve of 1 GiB, and when
the stream's number of channels changes, and after 20 000 gaps and settings changes. A client that disconnects does not end it, and any client may stop it. Writing never holds up the
device: frames that the disk does not take in time, like frames the device lost, are a gap.

The metadata is written when the recording starts, renewed while it runs and completed at its end
(`rfbench:complete`), so a recording of a server that died is readable. A new capture segment starts at every gap
(`rfbench:gap`, and a jump of `core:global_index` by the samples known to be lost) and at every change of the device's
settings (`core:frequency`, `rfbench:settings` with the frame's provenance, and `rfbench:sample_rate` when the rate
differs from the global `core:sample_rate`, which other SigMF readers use for the whole file).
With a [level calibration](#level-calibration) active at the start, the global `rfbench:level` is `{"calibration",
"offsets_db"}`: its name and, by channel, K for the center and gains set then (`null` where it does not cover them). The
samples are as the device delivered them.

An entry of `recordings.list` is `{"name", "address", "device", "datetime", "center", "sample_rate", "datatype",
"channels", "samples" (per channel), "seconds", "bytes", "gaps", "recording": bool}`, or `{"name", "address", "error", "recording"}` for files that
cannot be read. `address` opens the recording as a device of the [file plugin](plugins/file.md).

## Calibration

VNA error correction computed by the server ([measurement](measurement.md#calibration)), with an electronic calibration
module or by hand with a mechanical kit ([Manual calibration](#manual-calibration)).
The server finds both devices by their parameters' tags: a VNA by `vna.parameters` (with `spectrum.start`, `stop`,
`points`, `continuous`, `single_sweep`, `vna.if_bandwidth`, `generator.level`), a module by `ecal.port_standard`,
`ecal.coefficient_set`, `ecal.coefficients` and `ecal.stable`. `device` is always the VNA.

**Request fields.**

| Field | Meaning | Without it |
| --- | --- | --- |
| `ecal` | the module's device id | — |
| `ports` | `{"<VNA port>": "auto" \| "unused" \| <module port>}` | every VNA port `auto` |
| `set` | the module's coefficient set, a choice of its `coefficients.set` | the set it has selected |
| `stimulus_dbm` | the stimulus of the port detection | the VNA's maximum |
| `allow_unstable` | go on although the module's temperature is not stable | `false` |

`calibration.detect` finds which module port each `auto` VNA port is on; with no `auto` port nothing is switched or
swept. `calibration.run` detects the same way, then measures open, short and load on every assigned port and a through
per port pair with the VNA's own sweep settings (one port gives SOL, more give SOLT), and activates the result. The
previous calibration stays until then.

**While an operation runs** the two devices take no write, action or close (`busy`), and only the client that
started it cancels it (`operation.cancel`); its disconnect cancels it too. `operation.progress` carries the step as
`note` (`detecting ports: …`, `reading coefficients`, `measuring open`, `measuring short`, `measuring load`,
`measuring through 1-2`) and the part done as `fraction`. When it ends, however it ends, every module port is `none`
and the VNA has its settings back (of a device that was lost, nothing), and then `operation.done` is sent:

- `result` of both: `{"ports": [{"port": 1, "ecal_port": 1 | null}], "deviations": {"<VNA port>": [|ΔS| per module port]},
  "problem": "<why this cannot be calibrated>" | null}`; `calibration.run` adds `"calibration": "<label>"` and
  refuses with an `error` instead of reporting a `problem`.
- `error`: `cancelled`; `disconnected`; `busy` (temperature not stable); `invalid_argument` (the assignment, or a VNA
  not sweeping over frequency); `device_error` (an incomplete sweep, a missing coefficient, a port that does not see its
  standards, no solution); or the error of a device call.

A module or VNA that does not take a restoring write, or takes it changed, is not back as it was. The `operation.done`
then has `"restore_problem": "<what was not taken>"` beside its `result` or `error`.

**The active calibration** belongs to the VNA, for every client, until `calibration.clear`, a new run or load, or the
device's close. The server corrects the S-parameter frames before layer 2, and the VNA's parameter tagged
`vna.calibration` — in `device.values` and in each frame's provenance — reads the label: type, ports and calibrated span,
`SOLT 1,2 · 100 kHz–6 GHz`, followed by ` · level differs from -20 dBm` when the stimulus is not the calibration's, and
in provenance by ` · not applied` when the sweep lacks a parameter of the calibrated ports. Without a calibration it reads
what the device says (`None`). Points outside the span stay raw and the frame is `uncalibrated`.

**Files.** `calibration.save` answers with the file (the raw sweeps of the standards, their coefficients, the ports, the
serials and the level; the terms are solved again on load) and keeps a copy for the VNA's serial in the server's data
directory; a device without a serial has no copy. `calibration.load` without `file` loads that copy.

### Manual calibration

`calibration.manual.start` opens a calibration of the VNA over the given ports, each with its kit: the standards for a male and a
female port differ. A through is the one of its lower port's kit. Its steps are `open:<p>`,
`short:<p>` and `load:<p>` for every port and `through:<a>-<b>` for every pair (one port gives SOL, more give SOLT). The
user connects a standard and sends `calibration.manual.measure` with its step, in any order and as often as wanted:
the server stops the continuous run, selects the S-parameters of all the ports, takes one sweep with the VNA's
averaging, puts both settings back and keeps the raw sweep. The operation is one of [Calibration](#calibration): the VNA
takes no write or action meanwhile, `operation.cancel` ends it, and its `result` is `{"step": "<step>"}`.
`calibration.manual.solve` computes the calibration once every step is done and activates it, with the same file, label,
save and load as one made with a module.

The calibration belongs to the VNA, not to a connection: a client that disconnects (a reloaded page) leaves it, and any
client goes on with it. It ends with `solve`, `abandon`, the device's
close, or a change of a held setting: start, stop, points, IF bandwidth, stimulus level and average count. A
`device.write` of a held parameter is refused; one that changes them otherwise (center and span, a preset, a mode) ends
the calibration.

Every change is sent to the watchers as `calibration.manual`, and to a client that starts watching while one is open:
`session` is `null` once it is over, with `reason` when the server ended it.

### Kits

A kit is `{"name", "open", "short", "load", "through"}`; a standard that is missing is ideal. A standard is either its
model, the numbers printed on a kit, each optional ([measurement](measurement.md#kits)):

| Field | Unit | Standards |
| --- | --- | --- |
| `delay_ps` | offset delay, ps | all |
| `loss_gohm_s` | offset loss at 1 GHz, GΩ/s | all |
| `z0_ohm` | offset impedance, Ω (50) | all |
| `c0`, `c1`, `c2`, `c3` | 1e-15 F, 1e-27 F/Hz, 1e-36 F/Hz², 1e-45 F/Hz³ | `open` |
| `l0`, `l1`, `l2`, `l3` | 1e-12 H, 1e-24 H/Hz, 1e-33 H/Hz², 1e-42 H/Hz³ | `short`; `l0` also `load` |
| `r_ohm` | resistance, Ω (50) | `load` |

or `{"touchstone": "<the file's text>"}`: a one-port file of a reflection, a two-port file of the through (50 Ω, port 1
on the lower VNA port). The server keeps the kits in its data directory.

## Level calibration

The level of a receiver that reads dB relative to full scale in dBm ([measurement](measurement.md#level-calibration)).
`device` is a device with an `iq` stream, a center it can write (`spectrum.center`, else `iq.center`) and a tagged
sample rate. Calibrations are files per device serial (address without one) and name; the one used last is loaded when
the device opens. `name` is 1–64 letters, digits, spaces, `_`, `.` or `-`, not starting with `.`.

`calibration.level.run` measures one receiver and antenna, as the device is set, and adds that curve to the calibration
`name` (replacing the same receiver and antenna), saves and activates it. With two receivers, set `receiver` to one first.

| field | meaning |
| --- | --- |
| `generator` | the id of an open device with `generator.*` parameters, or `"manual"` |
| `loss_db`, `loss`, `loss_s2p` | the loss from generator to receiver, one is required: dB (0 for none), `[[Hz, dB], ...]`, or a base64 two-port Touchstone file (its S21) |
| `start_hz`, `stop_hz` | default: what generator and receiver share, from 1 MHz; required with `"manual"` |
| `points`, `max_points` | log grid, then midpoints where the line between two points is off by more than 0.5 dB (15 and 40; by hand 8 and 12) |
| `gain` | the reference gain in dB (default: the current one) |
| `gain_points` | frequencies at which every gain element is stepped (5, by hand 3; 0: none) |
| `max_gain_points` | with the midpoints: one in every interval, and more where a midpoint's steps lie over 0.5 dB off the line between its neighbours (13, by hand `gain_points`) |
| `level_dbm` | the generator level to begin with (default: -50 dBm at the input) |
| `settle_ms` | waited before every reading (300) |
| `check` | `true`: only whether the tone arrives; nothing is measured or saved, the result is `{"tone": true}` |

The input never gets more than -20 dBm, or 20 dB below `device.max_input_level` where that is lower: `level_dbm` above
it is refused and the level is raised only up to it. The level is otherwise raised or lowered by 10 dB while the tone is
less than 20 dB above the noise or clips. The run first checks that the reading rises with the output on. The generator
ends switched off (also after an error, a cancel, the client's disconnect), in its former mode and settings; the receiver's
settings are restored. While it runs, writes to both devices answer `busy`.

With `"manual"` the server sends `calibration.level.prompt` `{operation, frequency_hz, level_dbm, output}` and waits for
`calibration.level.continue`; its `level_dbm` states what was set when that is not the level asked.

`operation.progress` of a measured point adds `"point": {"hz", "k_db"?, "flags"}`. `operation.done` has
`result` = `<summary>` with `skipped` `[{"hz", "why", "element"?, "value"?}]` (`weak`, `clipped`, `frequency`); a point flag
With an open generator every point is also read 10 dB lower; where that step does not read as 10 dB the level is lowered
until it does, and later points stay below it. `nonlinear` marks a point where no step did.

`<summary>` is `{"name", "time", "source", "curves": [{"receiver", "antenna", "start_hz", "stop_hz", "points", "flagged"}]}`;
a list entry that cannot be read is `{"name", "problem"}`.

`calibration.level.import` takes an exported file, or a CSV table of `Hz,dB` rows (dBm = dBFS + dB) that holds for the
receiver, antenna and gains the device is set to; it does not activate it. `calibration.level.clear` deactivates.

`calibration.level` `{device, calibration: <summary> | null, streams: {"<stream>": [{"channel", "covered", "offset_db"?,
"why"?}]}}` is sent when the calibration or a channel's state changes and to a client that starts watching. `offset_db` is
K at the middle of the frame: a reference level in dBFS shows at `ref_level + offset_db` dBm.

## JSON encoding of model types

| Model type | JSON |
| --- | --- |
| `std::monostate` | `null` |
| `bool`, `std::int64_t`, `std::string` | boolean, number, string |
| `double` | number written with a fraction or exponent (`1.0`, `1e9`); NaN and infinities as the strings `"nan"`, `"inf"`, `"-inf"` |
| `std::vector<double>`, `std::vector<std::int64_t>` | array of numbers |
| `Bytes` | `{"base64": "..."}` |
| `Table` | `{"columns": [...], "rows": [[...], ...]}` |
| `Schema` and its parts | objects with the C++ field names; enums as their names (`"read_write"`, `"choice"`); the encoder writes every field, a decoder reads a missing field as its default |

Values are decoded with the parameter's type from the schema. Where no type exists (table cells, `info`, provenance of a
parameter absent from the current schema) the C++ codec reads a number with a fraction or exponent as `double` and one
without as `std::int64_t`; an empty array decodes as `std::vector<double>`. Values from the browser are converted to the
parameter's type by the server.

## Binary frames

One binary WebSocket message per frame:

| Offset | Content |
| --- | --- |
| 0 | `uint32` little endian: length `n` of the header |
| 4 | header: `n` bytes of UTF-8 JSON |
| 4 + n + pad | data: the channels back to back in header order, each `float32` little endian, complex values interleaved re, im. `pad` (0–3 zero bytes, not counted in `n`) aligns the data to 4 bytes |

Header fields: `device`, `stream`, `sequence`, `settings_sequence`, `time_start` and `time` (ISO 8601 UTC),
`device_sweep_count` (or null), `x` (`{"start", "stop", "count", "unit"}` or `{"points": [...], "unit"}`, where `count` is
the length of `points`), `y` (same form, or
null), `channels` (`[{"id", "unit", "complex"}]`), `provenance` ({id: value}), `info` ({id: value}), `complete`, `gap`,
`uncalibrated`, `overload`, `input_warning` (present only when the server warns of the input level:
`{"state": "near" | "over", "level": <dBm>, "max": <dBm>}` — the frame's highest level against the device's maximum
safe input, [measurement](measurement.md#input-warning)). Each channel holds `x.count` values (`x.count × y.count` when
`y` is given). A frame processed for one client by layer 2 also carries `measure` ([Layer 2](#layer-2)).

## Delivery

- A client receives frames of the devices it watches, per stream as chosen in `device.watch`:
  - `latest` (default for `trace` streams): at most one frame waits to be sent; a newer frame replaces an unsent one.
  - `all`: a queue of up to 1024 frames and 64 MiB of encoded frames per client and stream; when either is exceeded, the
    oldest frames are dropped (the newest one stays even when it alone is larger). The relay, recorders and layer 2
    outside the server use it; a jump in `sequence` shows what was dropped.
  - `none` (default for `iq` streams and for the streams computed from them): no frames.
- Text messages are never dropped and are sent before the frames that wait; the streams with waiting frames take
  turns. Queued `device.values` of one device are merged per id (the newest value wins).
- Text messages of one device arrive in the order they happened; a frame may arrive after text messages that happened
  later (its `settings_sequence` tells); a `device.values` caused by a write arrives before the write's
  response.

## Layer 2

The server computes markers and trace processing per client ([measurement](measurement.md)). Any client that may watch
a device may call these methods; the settings belong to the calling client and the device's trace stream, and are dropped
when the client unwatches the device or disconnects. A frame layer 2 does not use is sent as the device's frame,
without a `measure` header — unless the client has a transducer chain: then it is sent corrected, with a `measure` header
of empty `traces` and `markers` and the `transducers` entry; with a port extension or fixtures on, likewise, with the
`deembed` entry. An
S-parameter stream is another exception: it is processed with the default settings, so its frames carry a `measure`
header even for a client that set nothing ([measurement](measurement.md#group-delay)).

A device with an `iq` stream `S` has the trace stream `S.spectrum` in the schema the server sends, marked by the
field `source` (`S`) of the stream: the server computes it from `S`, per settings of the clients that watch it
([measurement](measurement.md#spectrum-from-iq)). A client that wants only the spectrum leaves `S` at `none`. Its frames
carry `x` in Hz around the center, `dBFS` (or `dBm` for an IQ in `V`) and, in `provenance`, `fft.rbw`,
`fft.enbw_ratio`, `fft.detector`, `fft.window`, `fft.size` and `fft.averages`; `gap` says IQ blocks were lost or
dropped. All `measure.*` methods apply to it as to a device's trace stream.

Beside it the schema has `S.time` (channels `i`, `q`, `amplitude`, `level`, `frequency`, `phase`; `x` in s from the start
of a capture) and `S.constellation` (the complex channel `iq`), both with `source` `S`, computed the same way
([measurement](measurement.md#views-of-iq-over-time)). Their frames carry the capture's settings in force as `iqv.*` in
`provenance` and the limits of the sample rate in `info`. `measure.*` applies to `S.time` as to a device's trace stream.
`S.demod` (the demodulated signal, channel `demod`, `x` in s) and `S.audio` (its spectrum, `x` in Hz) send frames only
with a demodulation set; their `info` carries its numbers and warnings as `demod.*`
([measurement](measurement.md#demodulation-of-iq)).

`measure.set` replaces the client's settings of one stream:

| Field | Value |
| --- | --- |
| `stream` | a stream of kind `trace` in the schema |
| `traces` | array, default: trace 1 `clear_write` on the stream's first channel and traces 2–6 `blank`; a trace the list does not name is `blank`; each `{"id", "source", "mode", "count", "math"}`: `id` an integer 1–6, unique in the list; `source` a channel of the stream or `""` (default: the stream's first); `mode` `clear_write`, `average`, `max_hold`, `min_hold`, `view` or `blank` (default `clear_write`); `count` an integer 2–10000, default 10, used by `average`; `math` (default `""`, none) the trace's math against another trace or a memory slot: `T<n>` (n 1–6, not the trace's own id) `Ta − Tb`, `+T<n>` `Ta + Tb` in power, `MEM1`–`MEM4` `Ta − MEMn` — the trace math ([measurement](measurement.md#trace-math)) |
| `trace_mode` | `clear_write` (the default only in a request that carries no `traces`), `average`, `max_hold`, `min_hold`: the legacy spelling of trace 1's mode; it sets trace 1's mode when the request carries it, after `traces`, and a request without `traces` takes trace 1 from it and `average_count` and leaves traces 2–6 blank |
| `average_count` | 2–10000, default 10; used by `average`: trace 1's count in the legacy spelling; it sets trace 1's count when the request carries it, and an absent one leaves a `traces` entry's count |
| `excursion` | dB, ≥ 0, default 6: the peak excursion of `next_peak`, `peak_left` and `peak_right` ([measurement](measurement.md#markers)) |
| `markers` | array, default empty; each `{"id", "kind", "channel", "trace", "trace_no", "x", "of", "db", "reference", "track", "enabled"}` |
| `measurement` | the one measurement layer 2 computes, or absent/`null` for none: `{"id": ..., ...}` with `id` one of `channel_power`, `aclr`, `obw`, `cnr`, `harmonics`, `toi`, `peak_table`, `burst`, `gate`, `am`, `cable_loss`, `phase_noise`, `sem` or `spurious`, and that kind's fields — `start`, `stop` (the window's two edges in the frame's x unit, `channel_power`, `aclr`, `cnr` and `cable_loss`; a missing one reads as 0), `gate_start`, `gate_stop` (the gate's two edges in seconds for `gate`, a missing one reading as the whole window), `adjacent` (`aclr`: up to 4 `{"offset", "bandwidth"}` pairs, the offset the distance in the frame's x unit from the main channel's centre to the adjacent channel's centre, the bandwidth above 0), `mode` (`obw`: `percent` — the default — or `db_down`), `percent` (`obw`: within 0–100, default 99), `db_down` (`obw`: above 0, default 3), `noise_offset`, `noise_bandwidth` (`cnr`: the noise band's centre offset from the carrier's centre in the frame's x unit and its width in the same unit, above 0), `fundamental` (`harmonics`: the given fundamental in the frame's x unit; absent, the highest point), `count` (`harmonics`: within 2–10, default 5), `window` (`harmonics`, `toi`: the search half-width in the frame's x unit, at least 0, default 0: the point nearest the expected frequency), `tone1`, `tone2` (`toi`: the given tones in the frame's x unit; absent, the two highest peaks), `peaks` (`peak_table`: within 1–100, default 10), `threshold` (`peak_table`, `burst`: the level in the channel's unit; `peak_table`: absent, no threshold; `burst`: the absolute on/off threshold when present, else the level `db` below the peak), `db` (`burst`: the on/off threshold's drop below the peak in dB, a number of at least 0, default 3), `length` (`cable_loss`: the cable's length in m, above 0; absent, no per-metre result), `carrier` (`phase_noise`, `spurious`: x of the carrier; absent, the highest point), `offsets` (`phase_noise`: up to 16 offsets above 0; absent, 1k, 10k, 100k, 1M), `sides` (`both`, the default, or `better`), `int_start`, `int_stop` (the jitter integral's offsets), `reference` (`sem`: `channel_power`, the default, or `peak`), `segments` (`sem`: 1–16 `{"start", "stop", "side", "dbc", "dbm", "ibw"}`, offsets from the window's middle, `side` `both`, `lower` or `upper`, at least one of `dbc` and `dbm`), `ranges` (`spurious`: 1–16 `{"start", "stop", "limit"}`), `margin` (dB, default 6), `exclude` (x each side of the carrier, default 0); `spurious` also reads `peaks` and `window`. A field that is no number, an `id` the server does not compute, or a value outside its kind's rule is refused with `bad_request` ([measurement](measurement.md#measurements)) |
| `limits` | array, default empty: the stream's [limit lines](measurement.md#limit-lines), up to 8; each `{"id", "name", "kind", "points", "interp", "format", "unit", "channel", "trace_no", "relative", "reference"}`: `id` a non-empty string, unique in the list; `name` the display name (optional); `kind` `upper` or `lower`; `points` at least 2 `{"x", "y"}` numbers, the x strictly ascending and all finite; `interp` `lin` or `log` (linear in x, or in log x — `log` needs every x above 0), default `lin`; `format` one of `logmag` (the default), `phase`, `delay`, `swr`, `mag`, `re`, `im` or `unwrap`: what an absolute line on a complex channel is evaluated in, in that format's unit — dB, °, s or none ([measurement](measurement.md#limit-lines)); `unit` the unit of the y values: the channel's unit for an absolute line on a real channel, `dB` for a relative one, the format's unit for a format line; `channel` (a channel of the stream; absent, the line applies to trace `trace_no`'s channel); `trace_no` (integer 1–6, default 1); `relative` (boolean, default false); `reference` (`ref_level` or the id of a marker of the stream, needed by a relative line) |
| `smoothing` | number within 0–100, default 0: the moving average's aperture in % of the span on the complex points, 0 off ([measurement](measurement.md#smoothing)) |
| `time_domain` | the stream's [time domain](measurement.md#time-domain) transform, or absent/`null` for none: `{"mode", "window", "kaiser_beta", "start", "stop", "points", "velocity_factor", "dtf_threshold", "gate"}` — `mode` `off` (the default), `lowpass_impulse`, `lowpass_step` or `bandpass`; `window` `rect` (the default), `hamming`, `hann` or `kaiser`; `kaiser_beta` a number of at least 0, default 6 (the `kaiser` window's β); `start`, `stop` the time grid's edges in s (default 0 to the alias-free range 1/Δf; `start` may go below 0, down to −1/(2Δf)); `points` an integer within 2–10001, default 1001; `velocity_factor` above 0 and at most 1, default 1 (for the distance); `dtf_threshold` a number, default −30 (the distance-to-fault threshold, dB re full reflection); `gate` `{"on", "start", "stop", "shape", "type"}` or `null`: `on` a boolean, `start`/`stop` the gate's edges in s (the gate may start below 0, down to −1/(2Δf)), `shape` `rect` (the default), `normal` (1 over the interval, rescaled Kaiser half-window edges of half the interval beyond each edge) or `wide` (the same, of the interval's width), `type` `bandpass` (the default) or `notch` ([measurement](measurement.md#time-domain)) |
| `delay_aperture` | number above 0, default 2: the group delay aperture — points either side of each point, or with `delay_aperture_unit` `hz` a frequency span in Hz centered on each point; a `pts` aperture must be an integer of at least 1, a non-integer one refused with `delay_aperture is not an integer of at least 1`, and an `hz` aperture narrower than one point step is clamped to ±1 point ([measurement](measurement.md#group-delay)) |
| `delay_aperture_unit` | `pts` (the default) or `hz`: what `delay_aperture` counts |
| `ripple` | array, default empty: the stream's [ripple tables](measurement.md#ripple-limits), up to 8; each `{"id", "name", "trace_no", "format", "bands"}`: `id` a non-empty string, unique in the list; `name` the display name (optional); `trace_no` (integer 1–6, default 1); `format` one of `logmag` (the default), `phase`, `delay`, `swr`, `mag`, `re`, `im` or `unwrap`; `bands` 1–64 `{"f1", "f2", "max"}` numbers, `f1 < f2` and all finite, the band's edges in the frame's x unit and `max` the ripple limit in the format's unit, at least 0 |
| `stop_on_fail` | boolean, default false: a failing frame stops the device's continuous run — the server writes the parameter tagged `spectrum.continuous` to `false`, the way the Stop button does, when the schema carries it, it is writable and its value is true ([measurement](measurement.md#limit-lines)) |
| `transducers` | array, default empty: the stream's [transducer chain](measurement.md#transducers), up to 8; each `{"name", "enabled", "kind", "points"}`: `name` a non-empty string, unique in the list; `enabled` a boolean, default true; `kind` `loss`, `gain` or `antenna` (at most one enabled); `points` 2–1024 `[Hz, dB]` pairs, the frequencies ascending above 0. Refused on an S-parameter stream |
| `port_extension` | object, default off: `{"on", "ports": [port 1, port 2]}`, each port `{"delay", "loss", "loss_hz", "dc_loss"}` — s, dB, Hz above 0 (default 1e9), dB; every number default 0 but `loss_hz`; other fields are ignored ([measurement](measurement.md#port-extension-and-fixtures)). `on` only on an S-parameter stream |
| `fixtures` | array, default empty: the stream's [fixtures](measurement.md#port-extension-and-fixtures), up to 8, each port's in the order they apply; each `{"name", "port", "mode", "vna_side", "enabled", "points"}`: `name` non-empty, unique per port; `port` 1 or 2; `mode` `deembed` (default) or `embed`; `vna_side` 1 (default) or 2, the file port that faces the VNA; `enabled` default true; `points` 2–2001 rows `[Hz, re S11, im S11, re S21, im S21, re S12, im S12, re S22, im S22]`, ascending from 0 Hz. Only on an S-parameter stream |
| `spectrum` | object, only for a computed spectrum stream, absent or `null`: the defaults; `{"rbw", "window", "detector"}`, every field optional: `rbw` a number of at least 0, the noise bandwidth of a bin in Hz, 0 (default) automatic (4096 points over the sample rate), met as closely as an FFT size of 64–65536 points allows; `window` `rectangle`, `hann`, `blackman_harris` (default) or `flat_top`; `detector` `average` (default) or `peak`. Refused: `spectrum is not an object`, `spectrum.rbw is not a number of at least 0`, `spectrum.window is not rectangle, hann, blackman_harris or flat_top`, `spectrum.detector is not average or peak`, `spectrum applies only to a computed spectrum stream` |
| `iq_view` | object, only for a computed `S.time`, `S.constellation`, `S.demod` or `S.audio` stream, absent or `null`: the defaults; `{"span", "offset", "bandwidth", "demod", "low_pass", "high_pass", "deemphasis", "source"}`, every field optional: `source` the IQ stream's channel the views are taken from (empty or one it does not carry: the first), `demod` `off` (default), `am`, `fm` or `pm`, `low_pass` and `high_pass` of the demodulated signal in Hz, `deemphasis` in s (0, 50e-6 or 75e-6), 0 off ([measurement](measurement.md#demodulation-of-iq)); `span` of one capture in s, `offset` of the channel filter from the center in Hz, its `bandwidth` in Hz, each 0 for the default ([measurement](measurement.md#views-of-iq-over-time)), values the sample rate does not allow brought into it. Refused: `iq_view is not an object`, `iq_view.span is not a number of at least 0`, `iq_view.offset is not a number`, `iq_view.bandwidth is not a number of at least 0`, `iq_view.demod is not off, am, fm or pm`, `iq_view.low_pass is not a number of at least 0`, `iq_view.high_pass is not a number of at least 0`, `iq_view.deemphasis is not 0, 50e-6 or 75e-6`, `iq_view.source is not a string`, `iq_view applies only to a computed IQ view stream` |
| `memory_math` | a slot name `MEM1`–`MEM4`, or absent/`null` for none — any other value is refused with `bad_request`: the trace math ([measurement](measurement.md#trace-math)) — data − memory in dB on real channels, data / memory on complex ones — replacing the displayed live trace |

While the chain applies to a frame, its `measure` header carries `transducers`:
`{"factors": [{"name", "kind"}, …], "revision": <integer>, "warnings": [...]}`: the enabled factors, a number that
changes when their kinds or points do (a rename keeps it) and why points have no value. The chain's
refusals read `transducers is not an array`, `a transducer must be an object with the transducer fields`,
`transducer X: kind is not loss, gain or antenna`, `transducer X: points are not [Hz, dB] pairs`,
`transducer X: a factor holds 2-1024 points`, `transducer X: the points are not ascending frequencies above 0 with a
number each`, `a transducer name is empty or used twice`, `more than 8 transducer factors`, `more than one antenna factor
is enabled` and `transducers do not apply to an S-parameter stream` (X the factor's name).

While the port extension or a fixture is on, the `measure` header of an S-parameter frame carries `deembed`:
`{"warnings": [...]}`, why points have no value or the fixtures do not apply; the frame's provenance names what
applied (`port_extension`, `fixtures`). The refusals read `port_extension is not {on, ports: [port 1, port 2]} with
numbers`, `port_extension: delay, loss and dc_loss are numbers and loss_hz is above 0`, `fixtures is not an array`,
`a fixture must be an object with the fixture fields`, `fixture X: points are not [Hz, 8 numbers] rows`,
`fixture X: a fixture holds 2-2001 points`, `fixture X: the points are not ascending frequencies from 0 with numbers`,
`a fixture name is empty or used twice on a port`, `a fixture's port and vna_side are 1 or 2`, `more than 8 fixtures`
and `port extension and fixtures apply only to an S-parameter stream`.

A marker's `id` is a non-empty string, unique in the list; `kind` is `x`, `peak`, `min`, `next_peak`, `peak_left`,
`peak_right`, `ndb` or `noise`; `channel` (a channel of the stream; absent, the marker sits on trace `trace_no`'s
channel — [measurement](measurement.md#markers)); `trace` (optional, the trace the
marker sits on: absent or `""` is the live processed trace, `MEM1`–`MEM4` a memory slot — any other value is refused
with `bad_request` — [measurement](measurement.md#markers-on-a-memory)); `trace_no` (integer 1–6, default 1: the
layer-2 trace the live marker sits on, its readout on that trace's result — [measurement](measurement.md#markers));
`x` (number, needed by `x` and
`noise`); `of` (the id of an earlier marker that resolves to the same channel — the same `channel` when given, else
the `trace_no`'s channel; on a memory, the same slot and channel — needed by `next_peak`, `peak_left`, `peak_right` and
`ndb`); `db` (number
> 0, needed by `ndb`); `reference` (optional, the id of an earlier marker: a delta
marker); a marker whose `of` resolves to another channel is not found; one whose `reference` resolves to another
channel is found, without `dx` and `dy`
([measurement](measurement.md#markers-on-a-memory)); `track` (boolean, default
true, used by `peak`, `min`, `next_peak`, `peak_left` and `peak_right`): false searches once and then keeps the marker at
the x found while the marker stays unchanged in later `measure.set`s; `enabled` (boolean, default true): false switches
the marker off — it carries no readout and is not drawn, and it leaves the peak chain below, but a marker that places
relative to it (`of` or `reference`) still resolves it on the frame
([measurement](measurement.md#markers)). The server applies the chain rule to every settings object: on one trace, the
first marker of the tracking peak chain stays as it is and each further tracking `peak` or `next_peak` marker becomes a
`next_peak` of the marker before it in the chain, so two tracking peak markers never sit on the same peak; the chain
never touches a marker's `reference`. `measure.set` answers with the
effective marker list — `{"markers": [...]}`, one entry per marker with the request's fields — which the client shows.
A settings object that breaks a rule is refused
with `bad_request` and the previous settings stay; the trace refusals read `a trace id is not within 1-6 or used
twice`, `trace N: source is not a channel of the stream`, `trace N: mode is not clear_write, average, max_hold,
min_hold, view or blank`, `trace N: count is not within 2-10000`, `trace N: math is not none, T1–T6, +T1–+T6 or
MEM1–MEM4`, `trace N: the math names its own trace` and `marker M1: trace_no is not within 1-6` (N the
trace's id, M1 the marker's id); the first also for an entry that is no object or whose `id` is no integer, the last
for a `trace_no` that is no integer either. The marker refusals read `a marker id is empty or used twice`, `a marker
must be an object with the marker fields`, `marker M1: kind is not x, peak, min, next_peak, peak_left, peak_right, ndb
or noise`, `marker M1: an x or noise marker needs x`, `marker M1: x is not a finite number`, `marker M1: the stream has
no channel X`, `marker M1: trace is not a memory slot`, `marker M1: of names no earlier marker`, `marker M1: db is not
a number above 0` and `marker M1: reference names no earlier marker`. The measurement refusals read `measurement is
not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am, cable_loss, phase_noise, sem or spurious` (an unknown `id` and a field that is no number), `measurement: a field of phase_noise, sem or spurious is of the wrong type`, `measurement: offsets are not up to 16 numbers above 0`, `measurement: sides is not both or better`, `measurement: int_stop is not above int_start`, `measurement: reference is not channel_power or peak`, `measurement: sem needs 1 to 16 segments`, `measurement: segments are not {start, stop, side, dbc, dbm, ibw} objects`, `measurement: a segment's offsets are not 0 <= start < stop`, `measurement: a segment's side is not both, lower or upper`, `measurement: a segment has no limit`, `measurement: a segment's bandwidth is not at least 0`, `measurement: spurious needs 1 to 16 ranges`, `measurement: ranges are not {start, stop, limit} objects`, `measurement: a range is not start < stop with a limit`, `measurement: margin or exclude is below 0`, `measurement: start is not a
number`, `measurement: stop is not a number`, `measurement: the channel's start is above its stop`,
`measurement:
adjacent is not an array`, `measurement: an adjacent channel is not {offset, bandwidth} numbers`, `measurement: more
than 4 adjacent channels`, `measurement: an adjacent bandwidth is not above 0`, `measurement: aclr needs an adjacent
channel`, `measurement: mode is not percent or db_down`, `measurement: percent is not within 0-100`, `measurement:
db_down is not above 0`, `measurement: the noise bandwidth is not above 0`, `measurement: the noise band overlaps the
carrier`, `measurement: count is not within 2-10`, `measurement: window is not a number of at least 0`,
`measurement: toi needs both tones or none`, `measurement: peaks is not within 1-100`, `measurement: length is not above
0` and `measurement: db is not a number of at least 0`. The limit refusals read `a limit id is empty or used twice`, `more than 8 limit lines`,
`a limit must be an object with the limit fields`, `limit L1: kind is not upper or lower`,
`limit L1: interp is not lin or log`, `limit L1: a line needs at least 2 points`, `limit L1: a line holds more than
256 points`, `limit L1: points are not {x, y} numbers`, `limit L1: the points are not ascending in x`, `limit L1: log interpolation needs points above 0`,
`limit L1: trace_no is not within 1-6`, `limit L1: the stream has no channel X` (X the channel id), `limit L1: a
relative line's unit is dB`, `limit L1: a relative line needs a reference`, `limit L1: reference names no marker`,
`limit L1: an absolute line carries no reference` and `stop_on_fail is not a boolean` (L1 the line's id); a `trace_no` that is no integer or a `points` entry that is no
object carries its line's refusal too. The VNA refusals read `smoothing is not within 0-100`, `delay_aperture is not
above 0`, `delay_aperture is not an integer of at least 1`, `delay_aperture_unit is not pts or hz`, `delay aperture is
wider than the span` (a `hz` aperture wider than
the device's last frame's x range, when that frame is known), `limit L1: format is not logmag, phase, delay, swr, mag,
re, im or unwrap`, `more than 8 ripple tables`, `a ripple id is empty or used twice`, `a ripple table must be an object
with the ripple table fields`, `ripple R1: trace_no is not within 1-6`, `ripple R1: format is not logmag, phase,
delay, swr, mag, re, im or unwrap`, `ripple R1: a table needs at least one band`, `ripple R1: a table holds more than 64 bands`,
`ripple R1: bands are not {f1, f2, max} numbers`, `ripple R1: a band needs f1 below f2`, `ripple R1: the max ripple is
not a number of at least 0` and `ripple R1: band 1 is outside the span` (a band that does not overlap the device's last
frame's x range, when that frame is known; R1 the table's id). The time_domain refusals read `time_domain is not an
object`, `time_domain mode or window is not a string`, `time_domain kaiser_beta, velocity_factor or dtf_threshold is not
a number`, `time_domain start or stop is not a number`, `time_domain points is not an integer`, `time_domain gate is not
an object`, `a time_domain gate must be an object with the gate fields`, `time_domain mode is not off,
lowpass_impulse, lowpass_step or bandpass`, `time_domain window is not rect, hamming, hann or kaiser`, `time_domain
kaiser_beta is not a number of at least 0`, `time_domain points is not within 2-10001`, `time_domain velocity_factor is
not above 0 and at most 1`, `time_domain dtf_threshold is not a number`, `time_domain gate shape is not rect, normal or
wide` and `time_domain gate type is not bandpass or notch`. A frame
the transform cannot carry — `low-pass needs start equal to the frequency step`, `time outside the alias-free range`,
`the time stop is below its start`, `the gate's stop is not above its start`, `the gate is outside the time range` — is
no refusal: it travels as the
result's `reason` and the frame keeps its untransformed channels ([measurement](measurement.md#time-domain)). The legacy
fields keep their own checks: a `trace_mode` outside the four
names is refused with `trace_mode is not clear_write, average, max_hold or min_hold` and an `average_count` outside
2–10000 with `average_count is not within 2-10000`; a `traces` entry's `count` is checked whatever its mode. A change of
a trace's mode, source or count restarts that trace's average or hold; a switch to `view` freezes its last result
instead. Settings whose traces are all `clear_write` or `blank` and carry no math, without markers, without limit lines,
without ripple tables, without a transducer factor, with the port extension off and no fixture, without a measurement, without `memory_math`, with a smoothing of 0, a time domain of `off` and the default
delay aperture, end the processing: the client receives the
device's frames again. The kinds and fields are additive: a settings object saved with fewer fields still loads, each
field it lacks reading as its default — one with only the marker kinds `x`, `peak`, `next_peak` and `ndb` loads, one
without `trace` or `memory_math` loads, one without `traces` or `trace_no` takes trace 1 from its `trace_mode` and
`average_count`, one without `format`, `ripple`, `smoothing` or `delay_aperture` reads every line as `logmag` and the
delay aperture the default ±2 points, and one without `time_domain` or `cable_loss` reads the time domain as `off` and
the measurement list has no `cable_loss`.

### Limit files

`measure.limit.import` and `measure.limit.export` carry a limit line as a file — the JSON text of its `measure.set`
limit object, or a CSV of its points — base64-encoded in `file`, as the memory files do. A file above 65536 bytes is
refused with `the file is too large`, and a line above 256 points with `limit L1: a line holds more than 256 points`
(L1 the line's id); the import refuses a malformed file with `the file is not JSON`, `the CSV needs a header row`,
`the CSV row is not x,y`, `the CSV header's interp is not lin or log`, `the CSV header's kind is not upper or
lower` or `the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap`, and a line that breaks a rule with
that rule's refusal.

The JSON file is one line object or an array of them, each with the fields of the `measure.set` `limits` entries; an
imported object without an `id` takes the lowest free one (`L1`, `L2`, …). The CSV file is one line: a first row
`# unit=<unit> interp=<lin|log> kind=<upper|lower> format=<format>` — `unit` and `interp` required, `kind` reading as
`upper` and `format` as `logmag` when absent — a second row `x,y`, and then one `x,y` row per point, numbers plain
(`9e6` reads as 9000000). The imported CSV line is absolute, with the file's unit, interpolation, kind and format, the
lowest free id and no name. The export writes
the line's own fields: JSON as its `measure.set` object with the `format` when it is no `logmag`, CSV with its unit,
interpolation, kind and the format when it is no `logmag`. The import merges
into the client's settings of the stream — a line whose id is held replaces it, the rest append — and answers with the
effective list, `{"limits": [...]}`, one entry per line with the fields the line carries.

### Ripple files

`measure.ripple.import` and `measure.ripple.export` carry a ripple table as a file — the JSON text of its `measure.set`
`ripple` object, or a CSV of its bands — base64-encoded in `file`, under the same 65536-byte cap and the same
`the file is too large` refusal. The JSON file is one table object or an array of them, each with the fields of the
`measure.set` `ripple` entries; an imported object without an `id` takes the lowest free one (`R1`, `R2`, …). The CSV
file is one table: a first row `# trace=<n> format=<format>` — `trace` required, `format` reading as
`logmag` when absent, an unknown name refused with `the CSV header's format is not logmag, phase, delay, swr, mag, re, im
or unwrap` — a second row `f1,f2,max`, and then one `f1,f2,max` row per band, numbers plain. The
imported table takes the file's trace, format and bands, the lowest free id and no name.
The export writes the table's own fields: JSON as its `measure.set` object with the `format` when it is no `logmag`,
CSV with its trace, bands and the format when it is no `logmag`. The
import merges into the client's settings of the stream — a table whose id is held replaces it, the rest append — and
answers with the effective list, `{"ripple": [...]}`. The import refuses a CSV with no header row, or a header carrying
no `trace`, with `the CSV needs a header row`; a `trace` outside 1-6 or no number with `the CSV header's trace is not
within 1-6`; a row that is no `f1,f2,max` with `the CSV row is not f1,f2,max`; and malformed JSON with `the file is not
JSON`. A table that breaks a rule carries that rule's refusal ([Layer 2](#layer-2)).

### Transducer files

`measure.transducer.import` and `measure.transducer.export` carry a factor as a file, base64-encoded in `file`, under the
65536-byte cap of the limit files. JSON is one factor object of `measure.set`'s `transducers` or an array of them. CSV is
one factor: a first row `# kind=<loss|gain|antenna> name=<name>` (the name takes the rest of the row), a second row
`f,db`, then one `Hz,dB` row per point, numbers plain. A factor without a name takes the lowest free `T<n>`; one whose
name the stream holds replaces it. The import refuses a malformed file with `the file is not JSON`,
`the CSV needs a header row`, `the CSV header's kind is not loss, gain or antenna` or `the CSV row is not f,db`, and a
chain that breaks a rule with that rule's refusal.

### Fixture files

`measure.fixture.import` carries a Touchstone 1.1 `.s2p` file ([measurement](measurement.md#port-extension-and-fixtures)),
base64-encoded in `file`, at most 524288 bytes; `name` names the fixture and `port` its VNA port.
A file under a name the port holds replaces that fixture's points and keeps its `mode`, `vna_side` and `enabled`;
another appends a `deembed` entry with `vna_side` 1. There is no export: the client holds the points.

### Memory slots

`measure.store`, `measure.clear`, `measure.save` and `measure.load` act on the memory slots MEM1–MEM4 of one client and
stream ([measurement](measurement.md#memory-traces)). `slot` is `MEM1`, `MEM2`, `MEM3` or `MEM4`.
The slots are the client's state per (device, stream) and survive a `measure.set` that ends the processing; they are
dropped when the client unwatches the device or disconnects.

The file of a slot is one binary frame message — the encoding of [Binary frames](#binary-frames) of the stored frame,
with the `measure` header carrying the slot's trace mode, the trace number it was stored from and the server's group
delay of the frame (`{"trace_mode": ..., "trace": ..., "delay": {...}}`; a file without it loads
as clear/write, trace 1, no delay): a `uint32` little-endian header length, the JSON header, 0–3 zero pad bytes and the channels' float32
data. It travels base64-encoded in the JSON of the method's result or params (`file`); the `file` of every answer below
is exactly this file of the slot, its header carrying the device id the server encoded it with — a save → load → save
round trip within one session is byte-exact. Every refusal about the file or the slot is `bad_request` with the reason
as the message; a device that does not exist answers `no_such_device` as elsewhere. `measure.save` answers with the
slot's file, and is refused with `memory MEM1 holds no trace` (the slot's name in place of MEM1) when the slot holds no
trace. `measure.load` parses the file — the mode, the trace number and the delay from the header JSON, the frame with the frame
decoder — and refuses a
message that is not a frame (a `file` that is not valid base64 included), one whose `stream` is not the stream named in
the request, one whose channels do not match the stream's — an id that is no channel of the stream, or a unit or
complex-or-not that differs from the device's last frame on that stream for that id when it has one (the unit of a
frame whose provenance has `transducers` is not compared: a corrected trace keeps its own) — or one whose frame
is 2-D (carries a `y` axis), each with the reason; it does not check the x axis (the memory's axis is its own; a mismatch
with the current
frames surfaces as the math's refusal). It stores the frame, the mode, the trace number and the delay into the slot and answers
with the stored frame's file; the loader reads `trace_mode`, `trace` and `delay` from the header and ignores every other field of
`measure` (as it ignores the device id), refusing a `trace_mode` that is not one of the five non-blank mode names of
[measurement.md#traces](measurement.md#traces) (`clear_write`, `average`, `max_hold`, `min_hold`, `view`; a file cannot
carry `blank`, no store makes one) with `the file's trace_mode is not a trace mode`, refusing a `trace` that is
not within 1–6 or no integer with `the file's trace is not within 1-6`, reading an absent `trace` as 1, and refusing a
`delay` that is not an object of arrays with `the file's delay is not an object of arrays`. `measure.store` replaces the slot's
content with the last frame layer 2 processed for the client on that stream and answers with the slot's file, so the
browser draws the memory without asking again; with no frame yet it is refused with `no frame yet`. Its optional `trace`
(integer 1–6, default 1) names the layer-2 trace the store is from: a `trace` that is not within 1–6 or not an integer
is refused with `trace is not within 1-6`, and a blank trace with `trace N is blank` (the trace's number in place of
N), both before the `no frame yet` check; the slot records the trace's mode and number.

The header field `measure` of a processed frame:

```json
{"trace_mode": "max_hold", "average_count": 10, "count": 12, "sweeps": 14, "device_trace_mode": "average",
 "traces": [{"id": 1, "source": "trace[1]", "mode": "max_hold", "average_count": 10, "count": 12, "sweeps": 14},
            {"id": 2, "source": "trace[2]", "mode": "average", "average_count": 4, "count": 7, "sweeps": 7,
             "math_reason": "the memory's x axis does not match the frame's"}],
 "memory_math": {"slot": "MEM1", "reason": ""},
 "measurement": {"id": "channel_power", "value": -40.1, "density": -110.2, "unit": "dBm", "warnings": []},
 "markers": [{"id": "m1", "channel": "trace[1]", "found": true, "x": 100000000.0, "y": -40.1, "unit": "dBm",
              "warnings": []},
             {"id": "m2", "channel": "trace[1]", "found": true, "x": 97500000.0, "y": -112.3, "unit": "dBm",
              "dx": -2500000.0, "dy": -72.2, "warnings": []},
             {"id": "m3", "channel": "trace[1]", "found": true, "x": 100000000.0, "y": -43.1, "unit": "dBm",
              "left": 99985000.0, "right": 100015000.0, "bandwidth": 30000.0, "warnings": []},
             {"id": "m4", "channel": "trace[1]", "trace": "MEM1", "found": true, "x": 95000000.0, "y": -119.0, "unit": "dBm",
              "noise": -164.0, "warnings": []},
             {"id": "m5", "channel": "s11", "found": true, "x": 2450000000.0, "unit": "",
              "y": {"re": -0.3, "im": 0.4},
              "formats": {"logmag": -6.02, "mag": 0.5, "phase": 126.9, "unwrap": 486.9, "re": -0.3, "im": 0.4,
                          "swr": 3.0, "rl": 6.02,
                          "z_r": 20.27, "z_x": 21.62, "z_mag": 29.64, "g": 0.0231, "b": -0.0246, "y_mag": 0.0337,
                          "delay": 1.2e-9},
              "warnings": []}],
 "delay": {"s11": [1.19e-9, 1.2e-9]},
 "unwrap": {"s11": [486.9, 487.2]},
 "time_domain": {"mode": "bandpass", "reason": "", "warnings": [], "time": [0.0, 1.0e-9],
                 "distance": {"reflection": [0.0, 0.15], "transmission": [0.0, 0.30]},
                 "channels": {"s11": [0.0, 1.0]}, "faults": {"s11": [{"distance": 0.15, "level_db": -3.2}]}},
 "time_gate": {"start": 0.2e-9, "stop": 0.6e-9},
 "limits": {"passed": false, "lines": [{"id": "L1", "name": "CISPR B QP", "passed": false, "worst_margin": -2.3,
                                        "worst_x": 100000000.0, "ranges": [[99800000.0, 100200000.0]], "unit": "dBm",
                                        "reason": ""},
                                       {"id": "L2", "name": "", "reason": "the line's unit is not the trace's unit"}]},
 "ripple": {"passed": true, "tables": [{"id": "R1", "name": "pass band", "passed": true, "unit": "dB",
                                        "bands": [{"f1": 2400000000.0, "f2": 2500000000.0, "max": 0.5,
                                                   "measured": 0.21, "passed": true, "reason": ""}]}]}}
```

- `traces`: one entry per non-blank trace, in trace-number order — the order of the frame's per-trace channels
  ([measurement](measurement.md#traces)); `source` the trace's resolved channel id (a `""` source reads as the stream's
  first channel); `count` and `sweeps` are that trace's counts, `average_count` its count
  setting; `math_reason` is present only when the trace carries a math that did not apply to this frame and names why
  ([measurement](measurement.md#trace-math)). The top-level `trace_mode`, `average_count`, `count` and `sweeps` mirror
  the lowest-numbered non-blank entry; a frame with no non-blank trace (markers only) carries none of those four fields
  and an empty `traces` array.
- `measurement`: present only when the settings name a measurement ([measurement](measurement.md#measurements)); `id`
  the measurement's id, `value` its headline result — absent when the frame gives none — `unit` the unit of `value`
  (the channel's unit for a power result, the frame's x unit for `obw`, `dB` for `cnr`, `%` for `am`) and `warnings` the
  reasons it carries no result. Per kind the result carries: `channel_power` — `density`, the power per Hz in the unit per Hz;
  `aclr` — `adjacent`, one entry per pair with `offset`, `bandwidth` and the `lower_power`, `lower_ratio`,
  `upper_power` and `upper_ratio` of its sides (powers in the channel's unit, ratios in dBc); `obw` — `lower`, `upper`
  and `centre`, the edges and the centre in the frame's x unit, and `offset`, the centre's offset from the span's
  centre; `cnr` — `carrier` and `noise` (the channel's unit), `density` (the noise density, in the channel's unit per
  Hz) and `cn0` in dB; `harmonics` — `fundamental_x`, `harmonics` (one entry per harmonic with `n`, the `x` its level was read
  at, `level` in dBc and `reason`, `outside span` or `no value` when it was not searched) and `thd_percent`, `thd_db`; `toi` —
  `tone1_x`, `tone1_power`, `tone2_x`, `tone2_power`, `im3_lower` and `im3_upper` (each with `x`, `power` in the
  channel's unit, `toi`, that side's third-order intercept in the channel's unit, and `reason`, `outside span` or `no value` when
  it was not searched); `phase_noise` (`unit` `dBc/Hz`) — `fundamental_x` and `carrier` (the carrier's x and level), `noise_points`
  (`{"offset", "level", "at_most", "reason"}`), `curve` (`{"x": offset, "y": dBc/Hz}`), `int_start`, `int_stop`,
  `jitter_deg`, `jitter_s`, `jitter_at_most`; `sem` (`value` the worst margin, dB) — `fundamental_x` (the window's
  middle), `carrier` (the reference level), `passed` (absent: no verdict), `segments`
  (`{"x", "level", "limit", "margin", "passed", "reason"}`); `spurious` (`value` the worst margin) — `fundamental_x`,
  `passed`, `found`, `spurs` (`{"x", "level", "limit", "margin", "range", "harmonic"}`, `range` from 1); `peak_table` — `peaks`, one `{"x", "y"}` per peak, y in the channel's unit; `burst` — `threshold`
  (the on/off threshold level used, in the channel's unit), `off_level` (the off level, in the channel's unit),
  `rise_time` and `fall_time` (the first burst's rise and fall, in s), `width` (the first burst's width, in s),
  `period` and `frequency` (the burst period in s and the repetition frequency in Hz, needing two bursts) and
  `duty_cycle` (the burst width over the period, %), `on_periods` (one `{"start", "end"}` per on-period, in s),
  `rise_points` and `fall_points` (one `{"x", "level"}` per 10 % and 90 % point of the first burst's rise and fall, the
  level in the channel's unit); `gate` — `peak` and `min`, the highest and the lowest level inside the gate, in the
  channel's unit; `am` — `frequency` (the modulation frequency, in Hz) and `vmax`, `vmin` (the envelope's highest and
  lowest level, in the channel's unit); `cable_loss` — `start_loss` and `stop_loss` (the one-way loss at the window's
  first and last points, in dB) and `per_metre` (the mean loss per metre, in dB/m, present only when `length` is given).
- `count`: frames in the result since the restart; `sweeps`: sweeps since the restart by the sweep counter; `count` <
  `sweeps` means sweeps were missed. Both are 1 under `clear_write`.
- `device_trace_mode`: the `tag_value` of the device's trace mode in the provenance, present only when it is not
  `clear_write` and a trace processes (`average`, `max_hold`, `min_hold` or `view`) too.
- `memory_math`: present only when the setting names a slot; `slot` is its name, `reason` is empty when the math
  applied to this frame, and otherwise names why it did not: `the memory's x axis does not match the frame's`,
  `the memory's channels do not match the frame's`, or `memory MEM1 holds no trace` (the slot's name in place of MEM1)
  — [measurement](measurement.md#trace-math).
- `limits`: present only when the settings carry [limit lines](measurement.md#limit-lines); `passed` the overall
  verdict — true when every evaluated line passes — and `lines` one entry per line in order: `id`, `name`, and for an
  evaluated line `passed`, `worst_margin` and `worst_x` (the smallest margin and its x), `ranges` the merged failing x
  ranges `[[start, end], ...]`, capped at 32, and `unit`, the unit the margins are in — the line's unit for an absolute
  line on a real channel, the format's unit (dB, °, s or none) on a complex one; a relative line ignores its format, so
  it reports `dB` on a complex channel and the channel's unit on a real one. A
  line skipped for a unit or reference it does not hold, a format a real channel does not have, or an x range holding no
  trace point, carries `id`, `name` and `reason` and no verdict.
- `delay`: present only when the processed frame carries a complex channel; one array of group delays in seconds per
  complex channel id — the first channel with that id — over the stream's delay aperture, the Group delay view's data
  ([measurement](measurement.md#group-delay)); every number is written with six significant digits, and a delay with no
  frequency step reads `"nan"`.
- `unwrap`: present only when the processed frame carries a complex channel; one array of unwrapped phases in degrees per
  complex channel id — the first channel with that id — the Phase view's unwrapped-phase data and what the `unwrap`
  limit and ripple lines evaluate; every number is written with six significant digits, and a point whose complex value
  is non-finite reads `"nan"`.
- `time_domain`: present only when the settings carry a [time domain](measurement.md#time-domain) whose mode is other
  than `off`; `mode` the mode that produced it, `reason` why the transform refused (empty when it computed — e.g.
  `low-pass needs start equal to the frequency step`, `time outside the alias-free range`, `the time stop is below its
  start`, `the gate's stop is not above its start`, `the gate is outside the time range`), `warnings` the reasons it
  carried (e.g. `the channel s11
  holds NaN points, treated as 0`), `time` the time grid in s (one per output point), `distance` the distance grid in m
  keyed `reflection` and `transmission`, `channels` one response array per complex channel id and `faults` the
  distance-to-fault list per reflection channel, each `{distance, level_db}` with the level in dB re full reflection.
  Every number is written with six significant digits, like `delay`.
- `time_gate`: present only when the time domain's gate validated and was applied — a gate the frame refuses reaches
  neither this field nor the provenance; `start` and `stop` the gate's two edges in s. The readout corner badges it and
  the time view draws it, and the frame's provenance carries the same interval as a `time_gate` table entry with the
  columns `start` and `stop` ([measurement](measurement.md#time-domain)).
- `ripple`: present only when the settings carry [ripple tables](measurement.md#ripple-limits); `passed` the overall
  verdict — true when every evaluated band passes — and `tables` one entry per table in order: `id`, `name`, and for an
  evaluated table `passed`, `unit` (the format's unit or the channel's) and `bands`, one entry per band in order with
  `f1`, `f2`, `max`, `measured` — the band's peak-to-peak, absent when the band holds no point — `passed` and `reason`.
  A table whose bands hold no point carries `id`, `name` and `reason` and no verdict.
- A readout that is not found has `found` false and no `x`, `y`, `dx`, `dy`, `left`, `right`, `bandwidth`, `noise`. On a
  complex channel `y` is `{"re", "im"}`, and an `ndb` readout there has no `y`. A found readout on a complex channel
  carries `formats` — the [VNA formats](measurement.md#vna-formats) of its point as one object of numbers: `logmag`,
  `mag`, `phase` (wrapped, °), `unwrap` (unwrapped, °), `re`, `im`, `swr`, `rl` (dB), `z_r`, `z_x`, `z_mag` (Ω), `g`, `b`, `y_mag` (S) and
  `delay` (s); NaN and infinities read as the `"nan"`, `"inf"` and `"-inf"` strings, as the doubles do. `trace` is present only when the marker
  sits on a memory slot (the example's m4 sits on MEM1, a clear/write memory, so its density is computed; a marker on a
  held memory carries no density and the warning `held trace`). `dx`, `dy` come with `reference`;
  `left`, `right`, `bandwidth` with `ndb`, whose `x` is the middle of the two and `y` the level `db` below `of`; `noise`
  with a `noise` marker, the noise power density N in the channel's unit per Hz (the browser shows `<unit>/Hz`), absent
  when the readout carries no density — any case [measurement.md#noise-marker](measurement.md#noise-marker) lists (no
  RBW, a detector outside `sample`/`rms`, a held trace, an averaging domain the rule does not name or the provenance
  lacks, a channel without a power scale, or a complex channel); the warning says which.
