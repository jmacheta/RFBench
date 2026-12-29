# Protocol

The server speaks one protocol to the web UI and to the relay, over a WebSocket at `ws://<host>:<port>/ws`; the same
HTTP server serves the web UI at `/`. Text messages are JSON; frames of measured data are binary messages.

Protocol version: `2`. Fields not described here are ignored by both sides.

## HTTP

`GET /` serves the files of the web UI directory, without directory listing: 404 for a missing file, 403 for a
directory. `GET /ws` upgrades to the protocol; a request with an `Origin` other than the server's own
address is refused, and one without `Origin` (no browser) is taken. `GET /recordings/<name>.sigmf-data` and `.sigmf-meta` download an [IQ
recording](#iq-recordings) as attachments; any other name under `/recordings/` is 404. There is no other endpoint.

## Text messages

Request (client → server): `{"id": 7, "method": "device.write", "params": {...}}`; `id` is a client-chosen integer.
Response: `{"id": 7, "result": {...}}` or `{"id": 7, "error": {"code": "busy", "message": "...", "target": "rbw"}}`.
Event (server → client): `{"event": "device.values", "params": {...}}`.

Error `code`s are the device model's `Code` names plus `no_such_device` and `bad_request`; `target` is `Error::id`,
present only when the error names one. An error means the call was not carried out; a write entry the device refused is
not an error but a result with `outcome` `rejected` (also an unknown id or a value that does not convert to the
parameter's type; an integer JSON number is accepted for a `real`). Times are ISO 8601 UTC with microseconds:
`2026-12-08T19:10:00.123456Z`.

A text message that is no JSON object, or lacks `id` or a string `method`, gets `bad_request` with `id` null. A `params`
that is no object reads as absent; an unknown method gets `bad_request`. `hello` must be the first request of a
connection; any other before it gets `bad_request`.

### Methods

| Method | Params | Result |
| --- | --- | --- |
| `hello` | `{"client": "webui", "protocol": 2}` | `{"server": "rfbench <version>", "protocol": 2, "client": "c1", "run": "<id>", "plugins": ["tinysa", ...]}`; `run` changes with every start of the server |
| `devices.discover` | `{"local": bool}` (optional) | `{"devices": [{"address", "label", "serial", "in_use", "open": bool, "role"?}]}`; `role` is `calibration_module` for a module a VNA is calibrated with and absent otherwise. `local: true` lists only this server's own devices, without the [remote plugin](plugins/remote.md)'s |
| `devices.list` | `{}` | `{"devices": [{"device", "address", "label", "serial"}]}`: open devices, `serial` as discovery gave it or empty. Both lists are sorted by plugin (the address up to `:`), `label`, `address` |
| `device.open` | `{"address"}` | `{"device": "<device id>"}`; opening an open address, or another address of a device with the same plugin and serial, returns its id |
| `device.close` | `{"device", "force": bool}` (`force` optional) | ends the client's use of the device, its watch included. `{"closed": true}`: nobody else used it or `force` was set; it closes and the watchers get `device.closed`. `{"closed": false, "users": n}`: it stays open for n other clients |
| `device.watch` | `{"device", "streams": {stream id: "latest" \| "all" \| "none"}}` (`streams` optional) | `{}`; then events `device.schema`, `device.values` (all values), frames; watching again changes the choice |
| `device.unwatch` | `{"device"}` | `{}` |
| `device.read` | `{"device", "ids": [], "refresh": bool}` | `{"values": {id: value}}`; empty `ids`: all. `refresh: true` reads the device; every other read is answered from the server's cache, which holds the values the watchers have heard (a value it does not hold, such as a large table, needs `refresh`) |
| `device.write` | `{"device", "changes": [[id, value], ...]}` | `{"results": [{"id", "outcome", "value", "message"}], "changed": {id: value}, "settings_sequence": n}` |
| `device.run` | `{"device", "action", "arguments": {id: value}}` | `{"operation": "<id>"}` |
| `device.autoset` | `{"device"}` ([Auto set](#auto-set)) | `{"operation": "<id>"}` |
| `device.preset` | `{"device"}` ([Preset](#preset)) | `{"operation": "<id>"}` |
| `operation.cancel` | `{"operation"}` | `{}`; any client may cancel an operation |
| `run.start` | `{"device", "stream", "profile", "inputs", "steps"?, "start"?, "stop"?}` ([Measurement runs](#measurement-runs)) | `{}` |
| `run.continue` | `{"device", "steps"?}` | `{}` |
| `run.stop` | `{"device"}`; any client may stop a run | `{}` |
| `run.clear` | `{"device"}` | `{}`; the run and its result are gone |
| `run.profiles` | `{}` | `{"profiles": [...]}`: the [profiles](#profile) of the standards the server ships, by `standard`, the newest `version` first |
| `response.run` | `{"device", "generator", "sweep", "start", "stop", "points", "log", "level_dbm" \| "frequency_hz", "settle_ms"}` ([Response](#response)) | `{"operation": "<id>"}` |
| `calibration.detect` | `{"device", "ecal", "ports", "stimulus_dbm", "allow_unstable"}` (all but `device` and `ecal` optional; [Calibration](#calibration)) | `{"operation": "<id>"}` |
| `calibration.run` | as `calibration.detect`, and `"set"` | `{"operation": "<id>"}` |
| `calibration.clear` | `{"device"}` | `{}`; the VNA's frames are raw again |
| `calibration.save` | `{"device"}` | `{"file": <Bytes>}`; also kept by the server for the VNA's serial |
| `calibration.load` | `{"device", "file": <Bytes>, "force": bool}` (`file` and `force` optional) | `{"calibration": "<label>"}` |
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
| `calibration.level.export` | `{"device", "name"}` | `{"file": <Bytes>}` |
| `calibration.level.import` | `{"device", "name", "file": <Bytes>}` | `<summary>` |
| `calibration.kit.list` | `{}` | `{"kits": [<kit>]}` ([Kits](#kits)) |
| `calibration.kit.save` | `{"kit": <kit>}` | `{}`; a kit of the same name is replaced |
| `calibration.kit.delete` | `{"name"}` | `{}` |
| `measure.methods` | `{}` | `{"methods": [...]}`: every measurement and its fields ([Measurements](#measurements)) |
| `measure.set` | `{"device", "stream", ...settings}` ([Layer 2](#layer-2)) | `{"markers": [...]}`, the effective marker list |
| `measure.reset` | `{"device", "stream"}` | `{}`; restarts every trace's average or hold |
| `measure.store` | `{"device", "stream", "trace", "memory"}` | `{"file": <Bytes>}` of the memory ([Memories](#memories)) |
| `measure.clear` | `{"device", "stream", "trace", "memory"}` | `{}`; empties the memory |
| `measure.save` | `{"device", "stream", "trace", "memory"}` | `{"file": <Bytes>}` ([Memories](#memories)) |
| `measure.load` | `{"device", "stream", "trace", "memory", "file": <Bytes>}` | `{"file": <Bytes>}` of the memory ([Memories](#memories)) |
| `measure.limit.import` | `{"device", "stream", "file": <Bytes>}` | `{"limits": [...]}`: the effective list ([Limit files](#limit-files)) |
| `measure.limit.export` | `{"device", "stream", "id", "format"}` | `{"file": <Bytes>}`; `format` `json` (default) or `csv` |
| `measure.ripple.import` | `{"device", "stream", "file": <Bytes>}` | `{"ripple": [...]}`: the effective list ([Ripple files](#ripple-files)) |
| `measure.ripple.export` | `{"device", "stream", "id", "format"}` | `{"file": <Bytes>}`; `format` `json` (default) or `csv` |
| `measure.transducer.import` | `{"device", "stream", "file": <Bytes>}` | `{"transducers": [...]}`: the effective chain ([Transducer files](#transducer-files)) |
| `measure.fixture.import` | `{"device", "stream", "port", "name", "file": <Bytes>}` | `{"fixtures": [...]}`: the effective list ([Fixture files](#fixture-files)) |
| `measure.extension.auto` | `{"device", "stream", "port"}` | `{"delay", "loss", "loss_hz", "dc_loss", "max_delay"}`: the [auto extension](measurement.md#port-extension-and-fixtures) of the port from the device's last frame; `max_delay` is the alias-free limit of the delay in s. It changes nothing |
| `measure.transducer.export` | `{"device", "stream", "name", "format"}` | `{"file": <Bytes>}`; `format` `json` (default) or `csv` |
| `record.start` | `{"device", "stream"?, "seconds"?, "bytes"?}` | `{"name": "<recording>"}` ([IQ recordings](#iq-recordings)) |
| `record.stop` | `{"device"}` | `{}`; also `{}` when nothing is being recorded |
| `recordings.list` | `{}` | `{"recordings": [...]}` ([IQ recordings](#iq-recordings)) |
| `recordings.delete` | `{"name"}` | `{}`; removes both files of a recording |

A device id is `<plugin>_<serial>`, the serial that of the `devices.discover` entry with every character outside
`[A-Za-z0-9_-]` as `-` (safe in links and URLs: `fsh_55030`). Without a serial it is `<plugin>_<n>` (per-plugin counter
from 1); an id another open device holds gets `_2`, `_3`. For an address no discovery round listed, the server first
asks the plugin's discovery about it. The id is final when `device.open` starts (`device.log` carries it from the first
event; `device.opening` names the device by address). Closing and reopening gives the same id. An open of a device whose
close is still running waits for it, so watchers hear `device.closed` before the new open's answer. A client id (`c1`,
`c2`, ...) is assigned when the WebSocket is accepted; `hello` returns it and the log names it.

The server pings a client silent for 5 s and disconnects one that answers none of six (about 35 s), which ends its
watches and cancels its running calibration (browsers and libraries answer pings). A send that makes no progress for 10
s ends the connection too. A client that reads slowly stays connected while it takes some data every 10 s.

- Opening does not watch. A client uses a device from its `device.open` (also of an open one) or `device.watch` until
  its `device.close` or its disconnect; `device.unwatch` does not end that. A device stays open until a `device.close`
  by or after its last user (or with `force`), a `disconnected` error or server exit: a disconnect alone never closes it.
- There is no owner: every client may write, run, record, calibrate and close (`force`) an open device. Writes run one after
  another, the last one wins, and every watcher gets the changes. One operation or calibration runs at a time (`busy`).
- A `calibration.level.run` and a `response.run` make both devices `busy` for everyone, a measurement run, a `device.autoset` and a `device.preset` their
  device.
- `operation.progress` and `operation.done` go to the client that started the operation. Operation ids (`o1`, `o2`, ...)
  are unique per server.

### Refusals

Every method but `hello`, `devices.discover`, `devices.list`, `device.open`, `operation.cancel`, `calibration.kit.*`,
`recordings.list` and `recordings.delete` reads `device`: missing or no string is `bad_request`; not open (or still
opening) is `no_such_device`.

| Method | Refusals beyond that |
| --- | --- |
| `hello` | `unsupported` when the `protocol` is present and no integer 2 |
| `device.open` | `bad_request` "there is no address" when the address is missing or no string; the address's parse error, `invalid_argument`; `invalid_argument` "there is no plugin named X"; the open's own error when `Driver::open` fails |
| `device.close` | `bad_request` when `force` is no boolean |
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
| `run.start` | `bad_request` "stream names no trace stream of X", for a malformed profile or input (the message names the step or limit and the field), an unknown step id, a `start` or `stop` that is no number, a limit in dBc without a power step before the sweeps, an overall window that leaves nothing, or a stream in a unit that converts to no power; `unsupported` when the device has no swept spectrum with a settable start and stop, or is a network analyzer; `busy` while it is in use by a calibration or run, or records |
| `run.continue` | `bad_request` "there is no run", "every chosen step is measured" or an unknown step id; `busy` and `unsupported` as for `run.start` |
| `run.stop` | `bad_request` "no run is under way" |
| `run.clear` | `busy` while the run is under way |
| `response.run` | `unsupported` when `device` has no spectrum whose center can be set or `generator` is no generator; `busy` as for `run.start`, for either device; `bad_request` for a malformed field or `start` not below `stop` |
| `device.autoset` | `unsupported` when the device has no swept spectrum stream with a settable start and stop, or is a network analyzer; `busy` as for `device.preset` |
| `device.preset` | `unsupported` when the schema has neither a `default_value` nor an action tagged `device.preset`; `busy` while the device is in use by a calibration or run, or records |
| `calibration.save` | `bad_request` without a calibration; `io_error` when the server cannot keep its copy |
| `calibration.load` | `bad_request` when there is no saved calibration, or the file is above 16 MiB, no calibration, damaged, without solution, or of another VNA without `force` |
| `device.write`, `device.run`, `device.close` | `busy` while a calibration uses the device |
| `measure.set`, `measure.reset` | `bad_request` when `stream` names no trace stream of the device; `measure.set` also refuses malformed layer-2 settings ([Layer 2](#layer-2)) |
| `measure.store`, `measure.clear`, `measure.save`, `measure.load` | `bad_request` when `stream` names no trace stream of the device or `trace` is not within 1–12 or `memory` not within 1–4; the file and memory refusals ([Memories](#memories)) |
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
| `run.status` | `{"device", "run": <run> \| null}` ([Measurement runs](#measurement-runs)) |
| `calibration.manual` | `{"device", "session": {"ports", "kits", "steps": [{"step", "standard", "ports", "done"}]} \| null, "reason"?}` ([Manual calibration](#manual-calibration)) |
| `calibration.level` | `{"device", "calibration", "streams"}` ([Level calibration](#level-calibration)) |
| `calibration.level.prompt` | `{"operation", "frequency_hz", "level_dbm", "output"}` ([Level calibration](#level-calibration)) |
| `operation.done` | `{"operation", "result": {id: value}}` or `{"operation", "error": {...}}`; a calibration's may carry `restore_problem` beside either ([Calibration](#calibration)) |

## IQ recordings

The server records a device's IQ stream as the plugin delivers it, whatever its clients watch, into two
[SigMF](https://sigmf.org) files in its data directory: `<name>.sigmf-data` (`cf32_le`) and `<name>.sigmf-meta`. The
name is `<serial or device id>_<yyyymmdd-hhmmss>` (UTC). A device records one stream at a time, `stream` or its first IQ
stream. A stream of several channels is recorded whole: `core:num_channels` and the samples interleaved by instant;
`rfbench:channels` is `[{"label"}]` by channel, each channel's antenna and gains are in the captures'
`rfbench:settings`. Sample indices, limits and gaps count instants; `bytes` counts all channels.

A recording is limited by `seconds` or `bytes` of data (10 s without either). It also ends on `record.stop`, when the
device closes or its mode has no IQ stream, when free disk space reaches the 1 GiB reserve, when the channel count
changes, and after 20 000 gaps and settings changes. A client's disconnect does not end it; any client may stop it.
Writing never holds up the device: frames the disk does not take in time, like lost frames, are a gap.

The metadata is written at the start, renewed while it runs and completed at the end (`rfbench:complete`), so a
recording of a server that died is readable. A new capture segment starts at every gap (`rfbench:gap`, and a jump of
`core:global_index` by the samples known lost) and at every settings change (`core:frequency`, `rfbench:settings` with
the frame's provenance, `rfbench:sample_rate` when the rate differs from the global `core:sample_rate`, which other
SigMF readers use for the whole file). With a [level calibration](#level-calibration) active at the start, the global
`rfbench:level` is `{"calibration", "offsets_db"}`: the name and, by channel, K for the center and gains then (`null`
where not covered). The samples are as the device delivered them.

A `recordings.list` entry is `{"name", "address", "device", "datetime", "center", "sample_rate", "datatype", "channels",
"samples" (per channel), "seconds", "bytes", "gaps", "recording": bool}`, or `{"name", "address", "error", "recording"}`
for unreadable files. `address` opens it as a device of the [file plugin](plugins/file.md).

## Calibration

VNA error correction computed by the server ([measurement](measurement.md#calibration)), with an electronic calibration
module or by hand with a mechanical kit ([Manual calibration](#manual-calibration)). Devices are found by their tags: a
VNA by `vna.parameters` (with `spectrum.start`, `stop`, `points`, `continuous`, `single_sweep`, `vna.if_bandwidth`,
`generator.level`), a module by `ecal.port_standard`, `ecal.coefficient_set`, `ecal.coefficients`, `ecal.stable`.
`device` is always the VNA.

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

- `result` of both:
  `{"ports": [{"port": 1, "ecal_port": 1 | null}], "deviations": {"<VNA port>": [|ΔS| per module port]}, "problem": "<why this cannot be calibrated>" | null}`;
  `calibration.run` adds `"calibration": "<label>"` and refuses with an `error` instead of reporting a `problem`.
- `error`: `cancelled`; `disconnected`; `busy` (temperature not stable); `invalid_argument` (the assignment, or a VNA
  not sweeping over frequency); `device_error` (an incomplete sweep, a missing coefficient, a port that does not see its
  standards, no solution); or the error of a device call.

A module or VNA that does not take a restoring write, or takes it changed, is not back as it was. The `operation.done`
then has `"restore_problem": "<what was not taken>"` beside its `result` or `error`.

**The active calibration** belongs to the VNA, for every client, until `calibration.clear`, a new run or load, or the
device's close. The server corrects the S-parameter frames before layer 2, and the VNA's parameter tagged
`vna.calibration` — in `device.values` and in each frame's provenance — reads the label: type, ports and calibrated
span, `SOLT 1,2 · 100 kHz–6 GHz` (`SOL`, `TRL`), followed by ` · level differs from -20 dBm` when the stimulus is not the
calibration's, and in provenance by ` · not applied` when the sweep lacks a parameter of the calibrated ports. Without a
calibration it reads what the device says (`None`). Points outside the span stay raw and the frame is `uncalibrated`.

**Files.** `calibration.save` answers with the file (the raw sweeps of the standards, their coefficients, the ports, the
serials and the level; the terms are solved again on load) and keeps a copy for the VNA's serial in the server's data
directory; a device without a serial has no copy. `calibration.load` without `file` loads that copy.

### Manual calibration

`calibration.manual.start` opens a calibration of the VNA over the given ports, each with its kit: the standards for a
male and a female port differ. A through is the one of its lower port's kit; with `unknown_through: true` it is any
reciprocal two-port, found from its own sweep ([measurement](measurement.md#terms-and-correction)). With `line_delay_ps` (above 0, two
ports) it is a through, reflect, line calibration instead: the steps are `short:<p>` for both ports, `through:<a>-<b>` and
`line:<a>-<b>`, the line that much longer than the through within 20° of phase; of the kits only the short of the lower port counts, for its sign.
Otherwise its steps are `open:<p>`, `short:<p>` and
`load:<p>` for every port and `through:<a>-<b>` for every pair (one port gives SOL, more give SOLT). The user connects a
standard and sends `calibration.manual.measure` with its step, in any order and as often as wanted: the server stops the
continuous run, selects the S-parameters of all the ports, takes one sweep with the VNA's averaging, puts both settings
back and keeps the raw sweep. The operation is one of [Calibration](#calibration): the VNA takes no write or action
meanwhile, `operation.cancel` ends it, and its `result` is `{"step": "<step>"}`. `calibration.manual.solve` computes the
calibration once every step is done and activates it, with the same file, label, save and load as one made with a
module.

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

dBm for a receiver that reads dB relative to full scale ([measurement](measurement.md#level-calibration)). `device` has
an `iq` stream, a writable center (`spectrum.center`, else `iq.center`) and a tagged sample rate. Calibrations are files
per device serial (address without one) and name; the one used last is loaded when the device opens. `name` is 1–64
letters, digits, spaces, `_`, `.` or `-`, not starting with `.`.

`calibration.level.run` measures one receiver and antenna, as the device is set, adds that curve to the calibration
`name` (replacing the same receiver and antenna), saves and activates it. With two receivers, set `receiver` to one
first.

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

The input never gets more than -20 dBm, or 20 dB below `device.max_input_level` where that is lower: a higher
`level_dbm` is refused and the level is raised only up to it. It is raised or lowered by 10 dB while the tone is less
than 20 dB above the noise or clips. The run first checks that the reading rises with the output on. The generator ends
off (also after an error, cancel or disconnect) in its former mode and settings; the receiver's settings are restored.
Meanwhile writes to both devices answer `busy`.

With `"manual"` the server sends `calibration.level.prompt` `{operation, frequency_hz, level_dbm, output}` and waits for
`calibration.level.continue`; its `level_dbm` states what was set when that is not the level asked. At the end the operator
switches the generator off; no prompt asks for it.

`operation.progress` of a measured point adds `"point": {"hz", "k_db"?, "flags"}`. `operation.done` has `result` =
`<summary>` with `skipped` `[{"hz", "why", "element"?, "value"?}]` (`why`: `weak`, `clipped`, `frequency`). With a
generator the server drives, every point is also read 10 dB lower; where that step does not read as 10 dB the level is
lowered until it does, and later points stay below it. A point flag `nonlinear` marks a point where no step did.

`<summary>` is
`{"name", "time", "source", "curves": [{"receiver", "antenna", "start_hz", "stop_hz", "points", "flagged"}]}`; a list
entry that cannot be read is `{"name", "problem"}`.

`calibration.level.import` takes an exported file, or a CSV table of `Hz,dB` rows (dBm = dBFS + dB) that holds for the
receiver, antenna and gains the device is set to; it does not activate it. `calibration.level.clear` deactivates.

`calibration.level`
`{device, calibration: <summary> | null, streams: {"<stream>": [{"channel", "covered", "offset_db"?, "why"?}]}}` is sent
when the calibration or a channel's state changes and to a client that starts watching. `offset_db` is K at the middle
of the frame: a reference level in dBFS shows at `ref_level + offset_db` dBm.

## Preset

`device.preset` puts a device back to its start settings in the mode it is in. The output tagged `generator.output` goes
off first and must be off before anything else happens. Then the device runs its own preset, the action tagged
`device.preset`, where it has one. Last, every parameter with a `default_value` is written, values before their "auto"
switches. What the server holds (calibrations, layer 2) stays. The result is `{"refused": [{"id", "message"}]}`, the
entries the device did not take.

## Auto set

`device.autoset` sets a swept analyzer up for the strongest signal at its input. It sweeps the whole range with the
[preset's](#preset) settings, first with the highest attenuation and then in steps of 10 dB down; it never sets 0 dB. A
device without an attenuation takes its `gain` from the lowest value up, never to the highest. A signal stands 15 dB
above the median of the sweep, and keeps its level within 5 dB at the neighbouring step: what does not is made in the
receiver. Around the signal the span narrows to ten times its width, at least 1 MHz, and the reference level goes 10 to 20
dB above it. Outputs and expert settings are left alone.
A `spectrum.image_rejection` is off for spans above 100 MHz and on below them: what goes away then was an image. The line
at 0 Hz is no signal. A spur that enters before the attenuator or gain is taken for one (LimeSDR: 1290.24 MHz, the 42nd
harmonic of its 30.72 MHz clock).

The result is `{"found": true, "frequency", "level", "unit", "stream", "channel"}` or `{"found": false}`. Without a signal,
after an error and after `operation.cancel` the device has its former settings back.

## Response

`response.run` steps the generator of one device and reads the level on another, for what is between them. `device` is
the receiver: its IQ stream where it reads dBFS (as for a [level calibration](#level-calibration)), else its swept
spectrum. `generator` is an open device with `generator.*` parameters in one of its modes.

| field | meaning |
| --- | --- |
| `sweep` | `"frequency"` (default) or `"level"` |
| `start`, `stop` | Hz, or dBm in a level sweep |
| `points` | 2–1001 (51), evenly spaced, or on a log grid with `log: true` (frequency only) |
| `level_dbm` | the generator level of a frequency sweep |
| `frequency_hz` | the frequency of a level sweep |
| `settle_ms` | waited before every reading, 0–10000 (100) |

The run keeps no level below a limit: what is between the devices is the user's. A frequency or level outside what the
devices reach ends it with `invalid_argument`. The output is off at the end and both devices have their former settings
back, as after a level calibration.

`operation.progress` of a measured point adds `"point": {"x", "in", "out", "flags"}`: `x` in Hz or dBm, `in` the level the
generator gave, `out` the level read. `flags` holds `overload`, and `weak` for less than 10 dB above the reading with the
output off. The result is `{"sweep", "unit", "floor", "points", "compression"}`: `floor` is that reading, `unit` is `dBm`
where the receiver is calibrated. `compression` of a level sweep is `{"db": 1, "gain_db", "in", "out"}`
([measurement](measurement.md#compression)), or `null` where the gain does not fall by 1 dB.

## Measurement runs

A run takes a swept analyzer through the steps of a profile, judges every sweep against the profile's limits and keeps
the result as a spectrum ([measurement](measurement.md#runs)). One device holds at most one run. The device takes no
write, action or close (`busy`) while the run is under way, and has its former settings back before the run is told as
ended, also after an error, `run.stop` or the server's exit. A run goes on when the client that started it leaves.

### Profile

```json
{"standard": "", "version": "", "test": "Custom",
 "inputs": [{"id": "width", "label": "Channel width", "min": 100}],
 "limits": [{"start": 30e6, "stop": 1e9, "level": -36, "unit": "dBm", "bandwidth": 100e3, "from": "zero"}],
 "steps": [
  {"id": "s1", "action": "sweep", "start": 30e6, "stop": 1e9,
   "conditions": {"rbw": 100e3, "vbw_ratio": 3, "detector": "peak", "trace_mode": "max_hold", "sweeps": 10}},
  {"id": "final", "action": "remeasure", "within": 6, "conditions": {"detector": "rms", "zero_span": true, "sweep_time": 0.03}}]}
```

| field | meaning |
| --- | --- |
| `action` | `power` (channel power of the window, the reference of limits in dBc), `sweep`, `obw`, `remeasure` |
| `within`, `on_above` | of `remeasure`: the emissions less than `within` dB (6) under their limit or over it; in zero span the mean of the part within `on_above` dB (≤ 0) of the maximum, absent: of all |
| `percent`, `inside` | of `obw`: the share of the power (99); `width` (the channel width), `channel` (both edges within carrier ± width/2) or `band`: what the result must fit in, absent: no verdict |
| `exclude` | `{"from": "carrier" \| "band", "widths", "at_least"}`: cut out of the step's windows, on both sides of the carrier or the band and this much beyond it |
| `start`, `stop` | Hz, or `{"widths": 2.5, "at_least": 100000}`: channel widths, not less than that many Hz |
| `from` | `zero` (default); `carrier`: both sides of it; `band`: outwards from the band |
| `level`, `level_stop` | at `start` and at `stop`, mirrored below the carrier or the band |
| `unit` | `dBm`, `dBµV`, `dBmV` (50 Ω) or `dBc` |
| `or_dbc` | a second level against the carrier; the higher of the two counts |
| `bandwidth` | Hz the level is per, or widths as above; absent: the RBW the step asks |
| `conditions` | `rbw`, `vbw_ratio`, `sweep_time`, `attenuation`, `ref_level` (dBm), `detector`, `trace_mode` (`clear_write`, `max_hold`, `average` over `sweeps`), `zero_span`; absent or `null`: as the device has it. `rbw` may be widths; any value may be `{"input": "<id>"}` |

At most 64 steps and 64 limits; step ids are unique. `inputs` of the request is `{"carrier"?, "width"?, "band_start"?,
"band_stop"?}` in Hz, required where the profile counts from them, and whatever a condition names; `run.start` refuses
a value outside the `min` and `max` of the profile's description of it, or not above its `above`, not below its `below`,
and applies its `default` where it is left out (`inputs` of `run.status` are the values used). `steps` names the steps to
do (absent: all), `start` and `stop` an
overall window that cuts every step. `run.continue` without `steps` measures the chosen steps not yet measured; with
`steps` it measures those again and keeps the others.

A profile of `run.profiles` also has `id` (unique), and `source` on its limits and steps: the table or clause the
numbers come from. Its `inputs` are descriptions (`id`, `label`, `kind` `number` or `choice`, `unit`, `default`, `min`, `max`,
`above`, `below`, `options`); `run.start` takes it as it is.

### State

`run.status` goes to every watcher of the device after `device.schema` and on each change, at most 5 a second.

```json
{"state": "running", "title": "EN 300 220-2 V3.3.1 Spurious TX", "profile": {}, "inputs": {}, "unit": "dBm",
 "passed": null, "judged": 2, "total": 6, "seconds_left": 42, "problem": "",
 "steps": [{"id": "s1", "name": "30 MHz–1 GHz", "windows": [{"start": 30e6, "stop": 1e9}], "state": "running",
            "sweep": 4, "sweeps": 10, "passed": null, "margin": 14.2, "at": 434e6,
            "used": {"rbw": 100e3, "detector": "peak"}, "warnings": []}],
 "limits": [{"from": 30e6, "to": 1e9, "y": -36, "y2": -36, "step": "s1", "margin": 4, "state": "close"}],
 "emissions": [{"id": 1, "x": 434e6, "level": -40, "limit": -36, "margin": 4, "step": "s1", "stage": "prescan",
                "harmonic": 0}],
 "warnings": []}
```

The run's `state` is `running`, `stopping`, `stopped`, `done` or `failed` (`problem` says why); a step's is `off`,
`waiting`, `running`, `measured` or `failed`. `unit` is the stream's: every level and limit is in it, a margin in dB.
`passed` of the run is false with any failure and true when every chosen step that judges passed; `judged` of `total` such
steps (every `sweep`, an `obw` with `inside`) have a verdict. `limits` are the pieces of the limit lines, one per limit and
window of a sweep step, each with its `margin` and `state` ([limit lines](measurement.md#limit-lines)); where the piece
holds emissions, theirs as measured last. An emission keeps its `id` from `prescan` to `final`. A `power` step has `value`, the channel
power; an `obw` step `value` in Hz. `used` is what the device read back (`rbw`, `vbw`, `detector`, `trace_mode`, `attenuation`, `ref_level`,
`sweep_time`, `points`). `seconds_left` follows from the sweeps done, `null` before the first.

### Result stream

A trace stream `S` that can run has a computed stream `S.run` ("Result") with its first channel: explicit x points
ascending, NaN between windows that do not touch, in `unit`, with the transducers and level offset of the client that
started the run already applied. It holds at most 32768 points, the maximum of those one stands for. A frame follows each
sweep, at most 5 a second, and one a new watcher. Its provenance is `run.title`, `run.state` and `run.time`.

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
`device_sweep_count` (or null), `x` (`{"start", "stop", "count", "unit"}` or `{"points": [...], "unit"}`, where `count`
is the length of `points`), `y` (same form, or null), `channels` (`[{"id", "unit", "complex"}]`), `provenance` ({id:
value}), `info` ({id: value}), `complete`, `swept` (only in a running sweep: the points measured so far, the rest from
the sweep before it or NaN; its `sequence` comes again with the whole sweep), `gap`, `uncalibrated`, `overload`, `input_warning` (present only when the
server warns of the input level: `{"state": "near" | "over", "level": <dBm>, "max": <dBm>}` — the frame's highest level
against the device's maximum safe input, [measurement](measurement.md#input-warning)). Each channel holds `x.count`
values (`x.count × y.count` when `y` is given). A frame processed for one client by layer 2 also carries `measure`
([Layer 2](#layer-2)).

## Delivery

- A client receives frames of the devices it watches, per stream as chosen in `device.watch`:
  - `latest` (default for `trace` streams): at most one frame waits; a newer one replaces an unsent one, but a running
    sweep never replaces a whole one.
  - `all`: up to 1024 frames and 64 MiB of encoded frames per client and stream; the oldest are dropped when either is
    exceeded (the newest stays even when it alone is larger). A jump of `sequence` shows the drop.
  - `none` (default for `iq` streams and streams computed from them): no frames.
- Text messages are never dropped and go before waiting frames; streams with waiting frames take turns. Queued
  `device.values` of one device are merged per id (newest wins).
- Text messages of one device arrive in the order they happened; a frame may arrive after later text messages (its
  `settings_sequence` tells); a `device.values` caused by a write arrives before the write's response.

## Layer 2

The server computes markers and trace processing per client ([measurement](measurement.md)). Any client may call these
methods; the settings belong to the client and the device's trace stream, and are dropped when it unwatches the device
or disconnects. A frame layer 2 does not use is sent as the device's frame, without a `measure` header. Exceptions: with
a transducer chain it is sent corrected, its header holding empty `traces` and `markers` and the `transducers` entry;
with a port extension, fixtures or another reference impedance, likewise with `deembed`; an S-parameter stream is processed with the default
settings, so its frames carry `measure` even for a client that set nothing ([group delay](measurement.md#group-delay)).

**Computed streams.** For a device with an `iq` stream `S` the server's schema also has, each with `source` `S`,
computed per the settings of the clients that watch it (a client that wants only these leaves `S` at `none`; `measure.*`
applies to `S.spectrum` and `S.time` as to a device's trace stream):

- `S.spectrum` ([spectrum from IQ](measurement.md#spectrum-from-iq)): `x` in Hz around the center, `dBFS` (`dBm` for IQ
  in `V`), provenance `fft.rbw`, `fft.enbw_ratio`, `fft.detector`, `fft.window`, `fft.size`, `fft.averages`; `gap` says
  IQ blocks were lost or dropped.
- `S.time` (channels `i`, `q`, `amplitude`, `level`, `frequency`, `phase`; `x` in s from the start of a capture) and
  `S.constellation` (complex channel `iq`) ([views](measurement.md#views-of-iq-over-time)): the capture's settings are
  `iqv.*` in `provenance`, the sample rate's limits in `info`.
- `S.ccdf` (channel `ccdf` in %, `x` in dB above the average): `info` carries `ccdf.average`, `ccdf.peak`,
  `ccdf.power_unit` and `ccdf.papr`.
- `S.demod` (channel `demod`, `x` in s) and `S.audio` (its spectrum, `x` in Hz) send frames only with a demodulation
  set; `info` carries its numbers and warnings as `demod.*` ([demodulation](measurement.md#demodulation-of-iq)).

After a `measure.*` request that changes what is shown, the last sweep is sent again, processed anew, before the answer.

`measure.set` replaces the client's settings of one stream (`stream`: a `trace` stream of the schema). A settings object
that breaks a rule is refused with `bad_request` (the message says which) and the previous settings stay. Fields are
optional unless said; ids are unique in their list; `trace_no` is an integer 1–12 (default 1). Older settings objects
with fewer fields still load (a missing field is its default). Settings that process nothing (only `clear_write`/`blank`
traces without math or smoothing, no markers, limits, ripple, transducer, level offset, port extension, fixture or measurement, time
domain `off`, default delay aperture) end the processing: the client gets the device's frames again.

| Field | Value |
| --- | --- |
| `traces` | [Traces](#traces); default: trace n `clear_write` on the n-th channel, the others `blank` |
| `trace_mode`, `average_count` | legacy spelling of trace 1's mode and count ([Traces](#traces)) |
| `excursion` | dB ≥ 0, default 6: peak excursion of `next_peak`, `peak_left`, `peak_right` ([markers](measurement.md#markers)) |
| `markers` | [Markers](#markers), default empty |
| `measurement` | [Measurements](#measurements), absent or `null`: none |
| `limits` | up to 8 [limit lines](#limit-lines) |
| `ripple` | up to 8 [ripple tables](#ripple-tables) |
| `time_domain` | [Time domain](#time-domain), absent or `null`: none |
| `delay_aperture` | above 0, default 2: group delay aperture ([group delay](measurement.md#group-delay)) |
| `delay_aperture_unit` | `pts` (default: points either side; an integer ≥ 1) or `hz` (a span centered on each point, clamped to ±1 point when narrower, refused when wider than the last frame's span) |
| `stop_on_fail` | boolean, default false: a failing frame writes `spectrum.continuous` `false` (as Stop does), when the parameter is writable and true |
| `transducers` | [transducer chain](#transducers-port-extension-fixtures), up to 8; not on an S-parameter stream |
| `level_offset` | dB, -200–200, default 0: added to every level ([transducers](measurement.md#transducers)); not on an S-parameter stream |
| `port_extension`, `fixtures`, `reference_ohm` | [port extension, fixtures and reference impedance](#transducers-port-extension-fixtures); only on an S-parameter stream |
| `spectrum` | only on `S.spectrum`; absent or `null`: defaults ([Computed stream settings](#computed-stream-settings)) |
| `iq_view` | only on `S.time`, `S.constellation`, `S.ccdf`, `S.demod`, `S.audio`; absent or `null`: defaults |

#### Traces

`traces` is a list of `{"id", "source", "mode", "count", "smoothing", "math", "offset"}`; a trace the list does not name is `blank`.

- `id`: integer 1–12. `source`: a channel of the stream, or `""` (default) for the first; several traces may share one.
- `mode`: `clear_write` (default), `average`, `max_hold`, `min_hold`, `view`, `blank`.
- `count`: integer 2–10000, default 10, for `average`; checked whatever the mode.
- `smoothing`: 0–100, default 0 (off): moving average aperture in % of the span, on complex points
  ([smoothing](measurement.md#smoothing)).
- `math` (default `""`): `-`, `+`, `*` or `/`, then `T<n>` (trace n, not its own) or `T<n>M<k>` (memory k of trace n);
  `*` and `/` on complex channels only ([trace math](measurement.md#trace-math)).
- `offset`: −200–200 dB, default 0, after the math.
- A change of mode, source or count restarts the trace's average or hold; a switch to `view` freezes its last result.
- Legacy `trace_mode` (`clear_write`, `average`, `max_hold`, `min_hold`) and `average_count` (2–10000) set trace 1 after
  `traces`, when sent. A request without `traces` takes trace 1 from them (mode default `clear_write`).

#### Markers

Each `{"id", "kind", "channel", "trace_no", "memory", "x", "of", "db", "reference", "track", "enabled"}`
([markers](measurement.md#markers)):

| Field | Value |
| --- | --- |
| `id` | non-empty string |
| `kind` | `x`, `peak`, `min`, `next_peak`, `peak_left`, `peak_right`, `ndb`, `noise` |
| `channel` | a channel of the stream; absent: trace `trace_no`'s channel |
| `trace_no` | the trace the marker sits on |
| `memory` | default 0; 1–4: on that memory of the trace ([markers on a memory](measurement.md#markers-on-a-memory)) |
| `x` | number; required by `x` and `noise` |
| `of` | id of an earlier marker on the same channel (and both on the trace or both on the same memory); required by `next_peak`, `peak_left`, `peak_right`, `ndb`; a different channel: not found |
| `db` | > 0, required by `ndb` |
| `reference` | id of an earlier marker: a delta marker (another channel: no `dx`, `dy`) |
| `track` | default true (`peak`, `min`, `next_peak`, `peak_left`, `peak_right`): false searches once and keeps the x while the marker stays unchanged |
| `enabled` | default true; off: no readout, not drawn, leaves the peak chain; others still resolve against it |

The **chain rule**: on one trace the first marker of the tracking peak chain stays as it is and each further tracking
`peak` or `next_peak` marker becomes a `next_peak` of the previous one, so two tracking peaks never share a peak;
`reference` is untouched. `measure.set` answers with the effective marker list, the request's fields per marker.

#### Measurements

`measurement` is `{"id": ..., "fields": {...}}`; the server computes one ([measurements](measurement.md#measurements)).
An unknown id or field, or a value outside the field's description, is refused by name.

`measure.methods` describes them, in the order a UI lists them: `{"methods": [{"id", "label", "group", "data",
"average", "fields"}]}`. `group` is `measure` or `standards`; `data` lists the streams it works on (`spectrum`,
`zero_span`, `sparam`, `sparam_power`); `average`: it wants an averaged trace. A field:

| Key | Meaning |
| --- | --- |
| `id`, `label`, `kind` | `kind`: `number`, `integer`, `choice` or `table` |
| `unit` | `x` (the frame's x unit), `hz`, `s`, `m`, `percent`, `db`, `level` (the channel's unit) or `""` |
| `min`, `max`, `above` | the range; `above` is an exclusive minimum |
| `optional` | may be absent or `null` |
| `default` | the value used when absent |
| `default_at`, `default_width` | where a UI starts it: a place in the span (0..1), a share of the span |
| `when` | `{"field", "value"}`: shown only then |
| `role` | `window_start`, `window_stop` (the channel window) or `carrier` |
| `options` | of a `choice`: `[{"value", "label"}]` |
| `columns`, `min_rows`, `max_rows`, `default` | of a `table`: its fields, its size and its starting rows |

#### Limit lines

Each `{"id", "name", "kind", "points", "interp", "format", "unit", "channel", "trace_no", "relative", "reference"}`
([limit lines](measurement.md#limit-lines)):

| Field | Value |
| --- | --- |
| `id`, `name` | non-empty string; optional display name |
| `kind` | `upper` or `lower` |
| `points` | 2–256 `{"x", "y"}`, finite, x strictly ascending |
| `interp` | `lin` (default) or `log` (in log x; every x above 0) |
| `format` | `logmag` (default), `phase`, `delay`, `swr`, `mag`, `re`, `im`, `unwrap`: what an absolute line on a complex channel is evaluated in, in that format's unit (dB, °, s or none) |
| `unit` | unit of y: the channel's (absolute, real channel), `dB` (relative), the format's |
| `channel` | a channel of the stream; absent: trace `trace_no`'s channel |
| `relative`, `reference` | default false; a relative line needs `reference` (`ref_level` or a marker id), an absolute one has none |

#### Ripple tables

Each `{"id", "name", "trace_no", "format", "bands"}` ([ripple limits](measurement.md#ripple-limits)): `format` as for
limit lines (`logmag` default); `bands` 1–64 `{"f1", "f2", "max"}` with `f1 < f2`, finite, in the frame's x unit, `max`
≥ 0 in the format's unit. A band that does not overlap the last frame's x range is refused.

#### Time domain

`time_domain` is
`{"mode", "window", "kaiser_beta", "start", "stop", "points", "velocity_factor", "dtf_threshold", "gate"}` ([time
domain](measurement.md#time-domain)):

| Field | Value (default) |
| --- | --- |
| `mode` | `off` (default), `lowpass_impulse`, `lowpass_step`, `bandpass` |
| `window` | `rect` (default), `hamming`, `hann`, `kaiser` |
| `kaiser_beta` | ≥ 0 (6) |
| `start`, `stop` | time grid edges, s (0 to the alias-free range 1/Δf; `start` down to −1/(2Δf)) |
| `points` | integer 2–10001 (1001) |
| `velocity_factor` | above 0, at most 1 (1), for distance |
| `dtf_threshold` | dB re full reflection (−30) |
| `gate` | `{"on", "start", "stop", "shape", "type"}` or `null`: edges in s (down to −1/(2Δf)); `shape` `rect` (default), `normal` (Kaiser half-window edges of half the interval beyond each edge) or `wide` (of the interval's width); `type` `bandpass` (default) or `notch` |

A frame the transform cannot carry is not a refusal: the result's `reason` says why and the channels stay untransformed.

#### Transducers, port extension, fixtures

- `transducers`: each `{"name", "enabled" (true), "kind": "loss" | "gain" | "antenna" (at most one enabled), "points"}`,
  2–1024 `[Hz, dB]` pairs, frequencies ascending above 0; names unique ([transducers](measurement.md#transducers)).
- `port_extension` (default off): `{"on", "ports": [port 1, port 2]}`, each `{"delay", "loss", "loss_hz", "dc_loss"}`
  (s, dB, Hz above 0 default 1e9, dB; others default 0; other fields ignored)
  ([port extension](measurement.md#port-extension-and-fixtures)).
- `fixtures`: up to 8, each port's in the order applied: `{"name", "port" 1 or 2, "mode" "deembed" (default) or "embed",
  "vna_side" 1 (default) or 2 (the file port facing the VNA), "enabled" (true), "points"}`, `name` unique per port,
  `points` 2–2001 rows `[Hz, re S11, im S11, re S21, im S21, re S12, im S12, re S22, im S22]`, ascending from 0 Hz.
- `reference_ohm`: Ω, above 0, default 50.
- While a level offset applies, `measure` has `level_offset` and `provenance` names it.
- While the chain applies, `measure` has `transducers`: `{"factors": [{"name", "kind"}], "revision", "warnings"}`
  (`revision` changes when kinds or points do, not on a rename; `warnings`: why points have no value). With an extension,
  a fixture or another reference impedance, an S-parameter frame's `measure` has `deembed`: `{"warnings"}`, and `provenance` names what applied
  (`port_extension`, `fixtures`, `reference_ohm`).

#### Computed stream settings

Every field is optional.

- `spectrum`: `rbw` ≥ 0 Hz (bin noise bandwidth; 0, default: automatic, 4096 points over the sample rate; met as closely
  as an FFT of 64–65536 points allows), `window` `rectangle`, `hann`, `blackman_harris` (default), `flat_top`,
  `detector` `average` (default) or `peak`.
- `iq_view`: `source` (IQ channel; empty or unknown: the first), `demod` `off` (default), `am`, `fm`, `pm`; `low_pass`,
  `high_pass` (Hz) and `deemphasis` (0, 50e-6 or 75e-6 s) of the demodulated signal, 0 off; `span` (one capture, s),
  `offset` and `bandwidth` (channel filter from the center, Hz), 0 for the default; values the sample rate does not
  allow are brought into it.

### Limit files

`measure.limit.import` / `.export` carry a line as JSON (its `measure.set` object) or CSV of its points, base64 in
`file`. The import takes at most 65536 bytes, one JSON object or an array, or one CSV line (sniffed: first non-blank
byte `{` or `[` is JSON), merges into the client's settings of the stream (a held id is replaced, others append) and
answers with the effective list, `{"limits": [...]}`, one entry per line with the fields it carries. An object without
`id` takes the lowest free `L<n>`. CSV is a row `# unit=<unit> interp=<lin|log> kind=<upper|lower> format=<format>`
(`unit` and `interp` required, `kind` `upper` and `format` `logmag` when absent), a row `x,y`, then one row per point,
plain numbers (`9e6`); the imported line is absolute, unnamed, with the lowest free id. Export writes the line's own
fields (`format` only when not `logmag`).

### Ripple files

As limit files, with the same size cap. JSON: table object(s) of `ripple` (no `id`: lowest free `R<n>`). CSV: one table,
`# trace=<n> format=<format>` (`trace` required, `format` `logmag` when absent), `f1,f2,max`, one row per band; the
imported table has the lowest free id and no name. Import answers `{"ripple": [...]}`.

### Transducer files

`measure.transducer.import` / `.export`, base64 in `file`, the 65536-byte cap. JSON: factor object(s) of `transducers`.
CSV: one factor, `# kind=<loss|gain|antenna> name=<name>` (the name takes the rest of the row), `f,db`, one `Hz,dB` row
per point. A factor without a name takes the lowest free `T<n>`; one whose name the stream holds replaces it.

### Fixture files

`measure.fixture.import` takes a Touchstone 1.1 `.s2p` ([fixtures](measurement.md#port-extension-and-fixtures)), base64,
at most 524288 bytes, for port `port` under `name`. A held name replaces that fixture's points and keeps `mode`,
`vna_side`, `enabled`; another appends a `deembed` entry with `vna_side` 1. There is no export (the client holds
points).

### Memories

`measure.store`, `.clear`, `.save`, `.load` act on one memory (`memory` 1–4, default 1) of one trace (`trace` 1–12, default 1) of one
client and stream ([memories](measurement.md#memories)). They survive a `measure.set` that ends the processing and are dropped on
unwatch or disconnect. Refusals are `bad_request` with the reason.

- `store` keeps the trace's channel of the last frame layer 2 processed and answers with its file, so the client draws it
  without asking. Refused: a blank trace, then `no frame yet`, then `trace <n> delivers no channel`.
- `save` answers with the file; `trace <n> has no memory <k>` when there is none.
- A file is one [binary frame](#binary-frames) message of the stored channel, base64, whose `measure` header holds
  `{"trace_mode", "delay": [...]}` (the server's group delay, one array per channel; absent: `clear_write`, none). A
  save → load → save round trip within a session is byte-exact.
- `load` reads `trace_mode` (`clear_write`, `average`, `max_hold`, `min_hold`, `view`) and `delay` from the header,
  ignoring the rest of `measure` and the device id. Of several channels it takes the trace's source, or else the first.
  Refused: not a frame (or bad base64), another `stream`, a channel unknown to the stream or whose unit or complex-ness
  differs from the device's last frame (unit not compared for a frame whose provenance has `transducers`), a 2-D frame.
  The x axis is not checked (a mismatch surfaces at the math).
- On an S-parameter stream `load` also takes a Touchstone 1.1 file of one or two ports (50 Ω). The answer is the frame made of it: the
  trace's parameter on the file's frequencies, `touchstone` true in the provenance. Refused: `line <n>: …`, `the file has one port and no
  s21`.

### The `measure` header of a processed frame

- `traces`: one entry per non-blank trace in number order (the order of the frame's per-trace channels): `id`, `source`
  (resolved channel), `mode`, `average_count`, `count`, `sweeps`, and `math_reason` when the math did not apply. The
  top-level `trace_mode`, `average_count`, `count`, `sweeps` mirror the lowest-numbered entry; without a non-blank trace
  they are absent and `traces` is empty. `count`: frames in the result since the restart; `sweeps`: sweeps since then by
  the sweep counter; `count` < `sweeps` means missed sweeps; both are 1 under `clear_write`.
- `device_trace_mode`: the `tag_value` of the device's trace mode in the provenance, only when it is not `clear_write`
  and a trace also processes (`average`, `max_hold`, `min_hold`, `view`).
- `markers`: one per marker: `id`, `channel`, `found`, `x`, `y`, `unit`, `warnings`; `memory` 1–4 when on a memory. Not
  found: `found` false and no `x`, `y`, `dx`, `dy`, `left`, `right`, `bandwidth`, `noise`. `dx`, `dy` come with
  `reference`; `left`, `right`, `bandwidth` with `ndb` (`x` their middle, `y` the level `db` below `of`); `noise`
  (density N in the channel's unit per Hz) with a `noise` marker, absent with a warning when there is none ([noise
  marker](measurement.md#noise-marker)). On a complex channel `y` is `{"re", "im"}` (none for `ndb`) and a found marker
  has `formats` ([VNA formats](measurement.md#vna-formats)): `logmag`, `mag`, `phase` (wrapped, °), `unwrap` (°), `re`,
  `im`, `swr`, `rl` (dB), `z_r`, `z_x`, `z_mag` (Ω), `g`, `b`, `y_mag` (S), `delay` (s); NaN and infinities as the
  `"nan"`, `"inf"`, `"-inf"` strings.
- `limits` (when set): `{"passed", "lines"}`, `passed` true when every evaluated line passes. Per line `id`, `name` and,
  when evaluated, `passed`, `worst_margin`, `worst_x`, `ranges` (merged failing `[start, end]`, at most 32), `segments`
  (`{"state", "margin"}` for each pair of the line's points, [limit lines](measurement.md#limit-lines)) and `unit`
  of the margins (the line's for an absolute line on a real channel, the format's on a complex one; a relative line:
  `dB` on a complex channel, the channel's on a real one). A line skipped (unit or reference it does not hold, a format
  a real channel lacks, no point in its x range) has only `id`, `name`, `reason`.
- `ripple` (when set): `{"passed", "tables"}`; per table `id`, `name` and, when evaluated, `passed`, `unit` and `bands`
  (`f1`, `f2`, `max`, `measured` = peak-to-peak, absent without a point, `passed`, `reason`); a table without points has
  only `id`, `name`, `reason`.
- `delay`, `unwrap` (complex channel present): one array per channel of the frame, `null` for a real one: group delay in s
  over the delay aperture ([group delay](measurement.md#group-delay)) and unwrapped phase in °; six significant digits,
  `"nan"` where undefined.
- `time_domain` (mode not `off`): `mode`, `reason` (empty when computed, e.g.
  `low-pass needs start equal to the frequency step`), `warnings`, `time` (s, one per output point), `distance` (m, keys
  `reflection`, `transmission`), `channels` (one response array per channel of the frame), `faults` (one list per
  channel, `{"distance", "level_db"}` in dB re full reflection, empty for a transmission); six significant digits.
- `time_gate` (only when the gate was applied): `{"start", "stop"}` in s; the provenance carries it too, as a
  `time_gate` table with columns `start`, `stop`.
- `measurement` (when set), the same shape for every one:

| Key | Meaning |
| --- | --- |
| `id`, `label` | the measurement and what the headline is |
| `value`, `unit`, `bound` | the headline; `bound` `min` (at least) or `max` (at most), else absent; without `value`, `reason` says why |
| `passed` | the verdict ([verdicts](measurement.md#measurements)); absent: no limit or not decided |
| `warnings` | texts |
| `rows` | `id`, `label`, `x`, `x_unit`, `value`, `unit`, `bound`, `limit`, `margin`, `passed`, `reason`; absent keys have nothing |
| `art` | what to draw over the trace: `bands` (`from`, `to`), `lines` (`x`), `levels` (`y`), `limits` (`from`, `to`, `y`, `y2`, `margin`, `state` as of [limit lines](measurement.md#limit-lines)), `marks` (`x`, `y`, `label`) |
| `curve` | `x`, `y`: L(f) of `phase_noise` |
