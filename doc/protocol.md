# Network protocol

The web UI talks to the server over this protocol, and so can your script. It is version `2`; fields not listed here are
ignored by both sides.

## Connection

- WebSocket `ws://<host>:<port>/ws`. Text messages are JSON; frames of measured data are binary messages.
- There is no password. A request with an `Origin` other than the server's own is refused; one without `Origin` (a script)
  is accepted.
- `GET /recordings/<name>.sigmf-data` and `.sigmf-meta` download a recording, `GET /monitors/<name>.jsonl` a monitor's
  log; `/` serves the web UI.

Request: `{"id": 7, "method": "device.write", "params": {...}}` with an integer or string `id` of your choice; `params` is an object.
Response: `{"id": 7, "result": {...}}` or `{"id": 7, "error": {"code": "busy", "message": "...", "target": "rbw"}}`.
Event: `{"event": "device.values", "params": {...}}`.

`hello` must be the first request. A message that is no JSON object, is nested more than 32 levels deep, lacks `id` or
`method`, or names an unknown method gets `bad_request`. Times are ISO 8601 UTC with microseconds.

Error codes: `invalid_argument`, `unsupported`, `busy`, `timeout`, `cancelled`, `device_error`, `disconnected`,
`io_error`, `no_such_device`, `bad_request`, `other_device`. `target` names the parameter or action, when there is one. An error means the
call was not carried out. A write the device refused is not an error: it is a result with `outcome` `rejected`.

## A first session

```text
> {"id":1,"method":"hello","params":{"protocol":2}}
< {"id":1,"result":{"server":"rfbench <version>","protocol":2,"run":"<id>"}}
> {"id":2,"method":"device.open","params":{"address":"sim:analyzer"}}
< {"id":2,"result":{"device":"sim_sim-1"}}
> {"id":3,"method":"device.watch","params":{"device":"sim_sim-1"}}
< {"event":"device.schema","params":{"device":"sim_sim-1","schema":{...},"jobs":{"autoset":true,...}}}
< {"event":"device.values","params":{...}}
< {"id":3,"result":{}}
> {"id":4,"method":"device.write","params":{"device":"sim_sim-1","changes":[["sweep.center",433.92e6],["sweep.span",2e6]]}}
< {"id":4,"result":{"results":[{"id":"sweep.center","outcome":"applied","value":433920000.0,"message":""}, ...],"changed":{...},"settings_sequence":2}}
< (binary frames of the stream "spectrum")
```

## Devices and sharing

A device id is `<plugin>_<serial>` (other characters become `-`), or `<plugin>_<n>` without a serial. It stays the same
after closing and reopening.

- Opening does not watch. A device stays open until a `device.close` by its last user (or with `force`), until it is lost,
  or until the server exits. A disconnect alone never closes it.
- There is no owner. Every client may write, run, record, calibrate and close an open device. Writes are applied one after
  another; every watcher sees them. One operation, calibration or recording runs at a time (`busy`).
- A run, auto set, preset and response or level calibration make their devices `busy`; the run and the calibrations hold
  them until done. `operation.progress` and `operation.done` go to the client that started the operation.
- The answer of a request that starts an operation comes before its events.
- The server drops a client that answers no ping for about 35 s. That ends its watches and cancels its calibration.

## Methods and events

`device` is the device id. `<Bytes>` is `{"base64": "..."}`. A method with a `device` answers `bad_request` without one and
`no_such_device` if it is not open.

### Methods

| Method | Params | Result |
| --- | --- | --- |
| `hello` | `{"protocol": 2}` | `{"server", "protocol", "run"}`; `run` changes on every server start |
| `devices.discover` | `{"local": bool}` optional | `{"devices": [{"address", "label", "serial", "in_use", "open", "role"?}]}`; `local`: without other servers' devices; `role`: `calibration_module` or `recording` |
| `devices.list` | | `{"devices": [{"device", "address", "label", "serial", "role"?, "plots", "generator"?}]}`: the open ones; `plots`: it has a stream to show; `generator`: it can drive a test signal |
| `device.open` | `{"address"}` | `{"device"}` |
| `device.close` | `{"device", "force"?}` | `{"closed": true}`, or `{"closed": false, "users": n}` when others use it |
| `device.watch` | `{"device", "streams"?: {stream: "latest" \| "all" \| "none"}}` | `{}`, then `device.schema`, `device.values` and frames |
| `device.unwatch` | `{"device"}` | `{}` |
| `device.read` | `{"device", "ids", "refresh"?}` | `{"values": {id: value}}`; empty `ids`: all. `refresh` reads the instrument, else the last known values |
| `device.write` | `{"device", "changes": [[id, value], ...]}` | `{"results": [{"id", "outcome": "applied" \| "coerced" \| "rejected", "value", "message"}], "changed", "settings_sequence"}` |
| `device.run` | `{"device", "action", "arguments"}` | `{"operation"}` |
| `device.autoset` | `{"device"}` | `{"operation"}`; the result is `{"found", "frequency", "level", "unit", "stream", "channel"}` |
| `device.preset` | `{"device"}` | `{"operation"}`; the result is `{"refused": [{"id", "message"}]}` |
| `operation.cancel` | `{"operation"}` | `{}`; any client may cancel |
| `run.start` | `{"device", "stream", "profile", "inputs", "steps"?, "start"?, "stop"?, "rbw"?}` | `{}` |
| `run.continue` | `{"device", "steps"?, "rbw"?}` | `{}`; without `steps`: the chosen ones not yet measured |
| `run.estimate` | as `run.start` | `{"steps": [{"id", "sweeps", "seconds"}], "seconds", "single": {"seconds", "rbw_hz"} or null, "suggested", "limits"}` |
| `run.stop` | `{"device"}` | `{}` |
| `run.clear` | `{"device"}` | `{}`; refused while the run is under way |
| `run.profiles` | | `{"profiles", "fields"}`: the standards' profiles; `fields` are the tables `steps` and `limits` of their form |
| `response.run` | `{"device", "generator", "sweep", "start", "stop", "points", "log", "level_dbm" \| "frequency_hz", "settle_ms", "reference"}` | `{"operation"}` |
| `calibration.detect` | `{"device", "ecal", "ports"?, "stimulus_dbm"?, "allow_unstable"?}` | `{"operation"}` |
| `calibration.run` | as detect, and `"set"?` | `{"operation"}` |
| `calibration.clear` | `{"device"}` | `{}` |
| `calibration.save` | `{"device"}` | `{"file": <Bytes>}`; the server keeps a copy for the VNA's serial |
| `calibration.load` | `{"device", "file"?, "force"?}` | `{"calibration"}`; `force`: of another VNA, else `other_device` |
| `calibration.manual.start` | `{"device", "ports": [1, 2], "kits"?, "unknown_through"?, "line_delay_ps"?}` | `{}` |
| `calibration.manual.measure` | `{"device", "step"}` | `{"operation"}` |
| `calibration.manual.solve` | `{"device"}` | `{"calibration"}` |
| `calibration.manual.abandon` | `{"device"}` | `{}` |
| `calibration.level.run` | see [Level calibration](#level-calibration) | `{"operation"}` |
| `calibration.level.continue` | `{"device", "operation", "level_dbm"?}` | `{}` |
| `calibration.level.list` | `{"device"}` | `{"calibrations", "active"}` |
| `calibration.level.load` | `{"device", "name"}` | the calibration's summary |
| `calibration.level.clear` | `{"device"}` | `{}` |
| `calibration.level.rename` | `{"device", "name", "to"}` | `{}` |
| `calibration.level.delete` | `{"device", "name"}` | `{}` |
| `calibration.level.export` | `{"device", "name"}` | `{"file": <Bytes>}` |
| `calibration.level.import` | `{"device", "name", "file": <Bytes>}` | the summary |
| `calibration.kit.list` | | `{"kits"}` |
| `calibration.kit.save` | `{"kit"}` | `{}`; replaces one of the same name |
| `calibration.kit.delete` | `{"name"}` | `{}` |
| `measure.methods` | | `{"methods"}`: every measurement and its fields |
| `measure.set` | `{"device", "stream", ...settings}` | `{"markers"}`: the effective markers |
| `measure.reset` | `{"device", "stream"}` | `{}`; restarts averages and holds |
| `measure.store` | `{"device", "stream", "trace", "memory"}` | `{"file": <Bytes>}` of the stored memory |
| `measure.clear` | `{"device", "stream", "trace", "memory"}` | `{}` |
| `measure.save` | `{"device", "stream", "trace", "memory"}` | `{"file": <Bytes>}` |
| `measure.load` | `{"device", "stream", "trace", "memory", "file"}` | `{"file": <Bytes>}`; also a Touchstone file on S-parameters |
| `measure.limit.import` | `{"device", "stream", "file"}` | `{"limits"}` |
| `measure.limit.export` | `{"device", "stream", "id", "format"?}` | `{"file"}`; `json` (default) or `csv` |
| `measure.ripple.import` | `{"device", "stream", "file"}` | `{"ripple"}` |
| `measure.ripple.export` | `{"device", "stream", "id", "format"?}` | `{"file"}` |
| `measure.transducer.import` | `{"device", "stream", "file"}` | `{"transducers"}` |
| `measure.fixture.import` | `{"device", "stream", "port", "name", "file"}` | `{"fixtures"}`; `file` is a `.s2p` |
| `measure.extension.auto` | `{"device", "stream", "port"}` | `{"delay", "loss", "loss_hz", "dc_loss", "max_delay"}`; changes nothing |
| `measure.transducer.export` | `{"device", "stream", "name", "format"?}` | `{"file"}` |
| `record.start` | `{"device", "stream"?, "seconds"? or "bytes"?}` | `{"name"}`; 10 s without a limit |
| `record.stop` | `{"device"}` | `{}` |
| `recordings.list` | | `{"recordings"}` with `name`, `address`, `center`, `sample_rate`, `seconds`, `bytes`, `gaps`, `recording` |
| `recordings.delete` | `{"name"}` | `{}` |
| `monitor.start` | `{"device", "stream", "limits"?, "threshold"?, "hysteresis_db"?, "hold_s"?}` | `{"name"}` of the log |
| `monitor.stop` | `{"device"}` | `{}` |
| `monitor.clear` | `{"device"}` | `{}`; refused while the monitor runs |
| `monitor.events` | `{"device"}` | `{"events"}`: every one held |
| `monitor.logs` | | `{"logs"}` with `name`, `device`, `stream`, `started`, `entries`, `bytes`, `active` |
| `monitor.delete` | `{"name"}` | `{}` |

### Events

| Event | Params |
| --- | --- |
| `device.schema` | `{"device", "schema", "jobs"}`: the whole schema and what the device can do, after watch and on every change |
| `device.values` | `{"device", "values": {id: value}, "settings_sequence"}`: changed values; all of them after a schema or a failed write |
| `device.busy` | `{"device", "busy", "until": time or null, "seconds": what is left of it or null, "note"}` |
| `device.opening` | `{"address", "until", "fraction", "note"}`: to those who asked to open |
| `device.unresponsive` | `{"device", "since": time or null when it answers again}` |
| `device.recording` | `{"device", "name", "active", "bytes", "seconds", "gaps", "reason", "limit_seconds" or "limit_bytes"}` |
| `device.closed` | `{"device", "reason": error or null}` |
| `device.log` | `{"device", "level", "message"}` |
| `operation.progress` | `{"operation", "fraction" or null, "note"}` |
| `device.progress` | `{"device", "fraction" or null, "note"}`: progress of a slow sweep |
| `run.status` | `{"device", "run": <run> or null}` |
| `monitor.status` | `{"device", "monitor": <monitor> or null}` |
| `calibration.manual` | `{"device", "session": {"ports", "kits", "steps": [{"step", "standard", "ports", "done"}]} or null, "reason"?}` |
| `calibration.level` | `{"device", "calibration", "streams"}` |
| `calibration.level.prompt` | `{"operation", "frequency_hz", "level_dbm", "output"}`: a manual generator step |
| `operation.done` | `{"operation", "result"}` or `{"operation", "error"}`; a calibration may add `restore_problem` |

## Values and schema

The schema is `{"device_label", "groups", "parameters", "actions", "streams"}`. A parameter has `id`, `label`, `type`,
`access` (`read`, `read_write`, `write`), `unit`, `ranges` (`min`, `max`, `step`), `allowed`, `choices` (`id`, `label`),
`columns` (tables), `shapes_data`, `tag` (its meaning, for example `spectrum.center`), `group` and `applies_when`.

Values are a boolean, number, string, array of numbers, table `{"columns", "rows"}`, `<Bytes>` or `null`. A real number is
written with a fraction or exponent; NaN and infinities are the strings `"nan"`, `"inf"`, `"-inf"`. Writes convert to the
parameter's type.

## Frames

One binary message per frame:

| Offset | Content |
| --- | --- |
| 0 | `uint32` little endian: header length `n` |
| 4 | header: `n` bytes of UTF-8 JSON |
| 4 + n + padding | the channels in header order, `float32` little endian, complex as re, im pairs; 0 to 3 zero bytes pad the data to 4 bytes |

Header: `device`, `stream`, `sequence`, `settings_sequence`, `time_start`, `time`, `device_sweep_count`, `x`
(`{"start", "stop", "count", "unit"}` or `{"points", "unit"}`), `y` (same or null), `channels`
(`[{"id", "unit", "complex"}]`), `provenance` (the settings it was measured with), `info`, `complete`, `swept` (points
measured so far in a running sweep), `gap`, `uncalibrated`, `overload`, `input_warning`
(`{"state": "near" | "over", "level", "max"}`) and, for a frame processed for you, `measure`. A channel holds `x.count`
values, or `x.count × y.count`.

Delivery, per stream in `device.watch`:

- `latest` (default for traces): at most one frame waits; a newer one replaces it.
- `all`: up to 1024 frames or 64 MiB wait; the oldest are dropped. A jump of `sequence` shows it.
- `none` (default for IQ streams and streams computed from them).

A held frame processed anew (`measure.set`) comes again with its `sequence`; otherwise a stream's `sequence` only rises.

No frame of a device follows the answer to its `device.unwatch` or its `device.closed`.

Text messages are never dropped and go before frames. A `device.values` caused by a write arrives before the write's
response; compare `settings_sequence` to know which settings a frame was measured with.

## Processing: measure.set

Markers, traces, measurements and limits are computed by the server, per client and stream, and dropped when you unwatch.
`measure.set` replaces your whole settings for one stream; a wrong field is refused and the old settings stay. For an IQ
stream `S` the schema also has computed streams `S.spectrum`, `S.time`, `S.constellation`, `S.ccdf`, `S.demod` and
`S.audio`.

```json
{"device": "sim_sim-1", "stream": "spectrum",
 "traces": [{"id": 1, "mode": "average", "count": 10}],
 "markers": [{"id": "M1", "kind": "peak"}],
 "measurement": {"id": "channel_power", "fields": {"start": 99e6, "stop": 101e6}},
 "limits": [{"id": "L1", "kind": "upper", "unit": "dBm", "points": [{"x": 88e6, "y": -30}, {"x": 108e6, "y": -30}]}]}
```

| Field | Value |
| --- | --- |
| `traces` | up to 12: `id`, `source` (channel), `mode` (`clear_write`, `average`, `max_hold`, `min_hold`, `view`, `blank`), `count`, `smoothing` (% of span), `math` (`-`, `+`, `*`, `/` then `T2` or `T1M1`), `offset` |
| `markers` | `id`, `kind` (`x`, `peak`, `min`, `next_peak`, `peak_left`, `peak_right`, `ndb`, `noise`), `channel`, `trace_no`, `memory`, `x`, `of`, `db`, `reference` (delta), `track`, `enabled` |
| `excursion` | peak excursion in dB (6) |
| `measurement` | `{"id", "fields"}`; `measure.methods` lists the ids and each field's kind, unit, range and default |
| `limits` | up to 8: `id`, `name`, `kind` (`upper`, `lower`), `points` (2 to 256, x ascending), `interp` (`lin`, `log`), `unit`, `format`, `channel`, `trace_no`, `relative`, `reference` (`ref_level` or a marker) |
| `ripple` | up to 8: `id`, `name`, `trace_no`, `format`, `bands` of `{"f1", "f2", "max"}` |
| `time_domain` | `mode` (`off`, `lowpass_impulse`, `lowpass_step`, `bandpass`), `window`, `kaiser_beta`, `start`, `stop`, `points`, `velocity_factor`, `dtf_threshold`, `gate` (`on`, `start`, `stop`, `shape`, `type`) |
| `delay_aperture`, `delay_aperture_unit` | group delay aperture, `pts` (2) or `hz` |
| `stop_on_fail` | a failing frame stops the sweep |
| `transducers` | up to 8: `name`, `enabled`, `kind` (`loss`, `gain`, `antenna`), `points` of `[Hz, dB]` |
| `level_offset` | dB, -200 to 200 |
| `port_extension` | `{"on", "ports": [{"delay", "loss", "loss_hz", "dc_loss"}, ...]}` |
| `fixtures` | up to 8: `name`, `port`, `mode` (`deembed`, `embed`), `vna_side`, `enabled`, `points` |
| `reference_ohm` | reference impedance (50) |
| `spectrum` | on `S.spectrum`: `rbw`, `window` (`flat_top`), `detector` (`average`, `peak`) |
| `iq_view` | on the other computed streams: `source`, `span`, `offset`, `bandwidth`, `demod` (`am`, `fm`, `pm`), `low_pass`, `high_pass`, `deemphasis` |

A processed frame's `measure` header holds `traces`, `markers` (`id`, `found`, `x`, `y`, `dx`, `dy`, `dy_unit`, ...), `limits` and
`ripple` (`passed`, per line `worst_margin`, failing `ranges` and `segments` with `state` `pass`, `close` or `fail`; a
relative limit line also `shift` `[x, y]`, the reference it stands on),
the report's `passed` false when a line or table fails, true when all of them are evaluated and pass, else absent;
`measurement` (`label`, `value`, `unit`, `bound`, `passed`, `warnings`, `unsuited_detector` (a noise density wants another detector), `rows`, and `art` to draw), `delay` and `unwrap`
for S-parameters, `time_domain` and `transducers`.

### Files

Imports take base64 in `file`: limit and ripple files up to 64 KiB, JSON (the object above) or CSV; transducers likewise;
fixtures a Touchstone 1.1 `.s2p` up to 512 KiB.

| File | CSV |
| --- | --- |
| limit | `# unit=dBm interp=lin kind=upper`, then `x,y`, then one point per row; also `format=`, `trace=`, `channel=`, and `reference=` on a relative line |
| ripple | `# trace=1 format=logmag`, then `f1,f2,max` |
| transducer | `# kind=loss name=cable`, then `f,db` |
| memory | one binary frame message, as sent |

`jobs` has a key per job the device can do in its present mode: `autoset`, `preset`, `run` (the streams), `level`
(`{"limit_dbm", "margin_db"}`: the input gets at most `limit_dbm`, and `margin_db` less than its maximum), `response`,
`generator`, `record`, `vna` and `ecal` (`{"ports"}`). A request for a job that is not there is refused as
`unsupported`.

## Calibration

`device` is the VNA. `calibration.run` with an electronic module (`ecal`) assigns `ports` (`{"<VNA port>": "auto" |
"unused" | <module port>}`), measures and activates. Its result is `{"ports", "deviations", "problem", "calibration"}`.
A manual calibration: `start`, then `measure` each `step` in any order, then `solve`; it ends if start, stop, points, IF
bandwidth, level or averaging change. Both devices are `busy` while it runs.

A kit is `{"name", "open", "short", "load", "through"}`; a standard is missing (ideal), `{"touchstone": text}` or a model
with `delay_ps`, `loss_gohm_s`, `z0_ohm`, `c0` to `c3` (open), `l0` to `l3` (short, `l0` for load) and `r_ohm`.

## Level calibration

`device` is a receiver with an IQ stream; `name` is the calibration's name.

| Field | Meaning |
| --- | --- |
| `generator` | the id of an open generator, or `"manual"` |
| `loss_db`, `loss`, `loss_s2p` | the loss in between, one required: dB, `[[Hz, dB], ...]` (ascending, above 0 Hz) or a base64 `.s2p` (its 0 Hz row is left out) |
| `start_hz`, `stop_hz` | the range; required with `"manual"` |
| `points`, `max_points`, `gain`, `gain_points`, `max_gain_points` | how densely frequency and gain are measured |
| `level_dbm`, `settle_ms` | first generator level, wait before each reading (300 ms) |
| `check` | only test that the tone arrives |

The input gets at most -20 dBm. `record.start` writes the active calibration into the recording.

## Response

`response.run` steps a `generator` and reads `device`: `sweep` `"frequency"` (default) or `"level"`, `start` to `stop` in
`points` (2 to 1001), `log` for a log grid. Each `operation.progress` carries `point`:
`{"x", "in", "out", "gain", "against", "flags"}` (`overload`, `weak`); `gain` is `out - in` in dB. `reference` is the
`points` of an earlier result (`x`, `in`, `out`; ascending by `x`): `against` is then the gain above the reference's,
interpolated at `x`, and is absent outside it. The result has `points`, `floor`, `unit` and `compression` (the 1 dB point). The output is off at the
end and both devices get their settings back. A generator that does not set a frequency as asked ends it.

## Measurement runs

`run.start` takes a profile as described in [Standards](measurements.md#standards) and `inputs`
(`{"carrier", "width", "band_start", "band_stop"}` in Hz, plus what the profile names). `run.status` reports:

```json
{"state": "running", "title": "...", "unit": "dBm", "passed": null, "judged": 2, "total": 6, "seconds_left": 42,
 "steps": [{"id": "s1", "state": "running", "sweep": 4, "sweeps": 10, "passed": null, "margin": 14.2, "warnings": []}],
 "limits": [{"from": 30e6, "to": 1e9, "y": -36, "y2": -36, "step": "s1", "margin": 4, "state": "close"}],
 "emissions": [{"id": 1, "x": 434e6, "level": -40, "limit": -36, "margin": 4, "passed": true, "stage": "prescan"}]}
```

`rbw` is `"profile"` (default) or `"single"`: with `single` the sweep steps that ask an RMS detector and an RBW above
10 kHz, under limits that count in 10 kHz or wider, are swept with 10 kHz; the limits still count in the step's RBW or their
own bandwidth, and a max hold of such sums reads a pulsed signal high (the step says so). Without such a chosen step
`single` is refused. `run.continue` without `rbw` keeps the run's, and `run.status` reports it.

`run.estimate` changes nothing and is answered while the device sweeps or is busy. `seconds` is the profile's way (the
steps and the settings before the first sweep),
`single` the other as `{"seconds", "rbw_hz"}` (null where no step allows it), `steps` are those of the `rbw` asked; a time is null
while the server has timed no sweep of the device, for `single` none of 10 kHz or narrower. `suggested` is `single` when
that is known and not slower. A remeasure step counts the emissions found so far. `limits` is the limit line of the plan, as in the run's state,
empty where no edge or reference is known yet.

`state` is `running`, `stopping`, `stopped`, `done` or `failed` (`problem` says why); a step's is `off`, `waiting`,
`running`, `measured` or `failed`. The result is the trace stream `<stream>.run`. A run goes on when its client leaves,
and the device gets its settings back before the run ends.

## Monitoring

`monitor.start` watches every whole sweep of a swept spectrum `stream` and notes each time it goes over a limit; it
configures nothing, and the device is not busy. `limits` as in `measure.set`; without them the caller's own limits of the
stream. Without limit lines a `threshold` in the trace's unit. The caller's transducers and level offset apply, as in a
run. `hysteresis_db` is 1 and `hold_s` 2 unless given. `monitor.status` comes at most once a second, and at once on a new
event:

```json
{"stream": "spectrum", "state": "running", "name": "...", "started": "...", "unit": "dBm", "threshold": -50,
 "limits": [], "hysteresis_db": 1, "hold_s": 2, "sweeps": 512, "problem": "", "total": 2, "dropped": 0,
 "events": [{"id": 1, "start": "...", "end": null, "x": 434e6, "level": -40, "limit": -50, "margin": -10, "count": 7},
            {"id": 2, "start": "...", "end": "...", "note": "settings changed"}],
 "timeline": {"start": "...", "bin_s": 1, "margins": [12.5, -10, null],
              "states": ["pass", "fail", null]}}
```

An event is a signal over the limit; it lasts while the signal stays within a few RBW and ends once it was `hold_s`
below the limit less `hysteresis_db`. `x`, `level`, `limit` and `margin` (dB, negative over the limit) are of its worst
sweep, `count` the sweeps over the limit, `end` the last sweep it was seen. An entry with a `note` (`settings changed`
when the axis moved, `gap`, `device lost`, `device closed`) has no signal. `events` holds the newest 1000 of `total`,
oldest first; `dropped` counts those beyond 10000 that are gone. `timeline` is the worst margin per bin and its state (`close` within 6 dB), up to 720 bins;
`bin_s` doubles when they are full. `problem` says why nothing is judged, or which line is not.

Every finished entry is appended to the log, a JSON object per line after a first line that describes the monitor. A
monitor goes on when its client leaves; it ends on `monitor.stop` or with the device.

## Recordings

A recording is two [SigMF](https://sigmf.org) files (`cf32_le`), with all channels of the stream, gaps as new capture
segments and the settings in the metadata. It ends at its limit, on `record.stop`, when the device closes, or when less
than 1 GiB of disk is free. `file:<name>` opens it as a device.
