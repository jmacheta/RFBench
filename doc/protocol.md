# Protocol

The server speaks one protocol to the web UI (and later to other servers). It runs over a WebSocket at `ws://<host>:<port>/ws`;
the same HTTP server serves the web UI's files at `/`. Text messages are JSON; frames of measured data are binary messages.

Protocol version: `1`. Fields not described here are ignored by both sides.

## Text messages

Request (client → server): `{"id": 7, "method": "device.write", "params": {...}}`; `id` is a client-chosen integer.
Response: `{"id": 7, "result": {...}}` or `{"id": 7, "error": {"code": "busy", "message": "...", "target": "rbw"}}`.
Event (server → client): `{"event": "device.values", "params": {...}}`.

Error `code`s are the device model's `Code` names plus `not_controller`, `no_such_device`, `bad_request`.

### Methods

| Method | Params | Result |
| --- | --- | --- |
| `hello` | `{"client": "webui", "protocol": 1}` | `{"server": "rfbench <version>", "protocol": 1, "plugins": ["tinysa", ...]}` |
| `devices.discover` | `{}` | `{"devices": [{"address", "label", "serial", "in_use", "open": bool}]}` |
| `devices.list` | `{}` | `{"devices": [{"device", "address", "label", "controller": client id or null}]}` (open devices) |
| `device.open` | `{"address"}` | `{"device": "<device id>"}`; opening an open address returns its id |
| `device.close` | `{"device"}` | `{}`; controller only |
| `device.watch` | `{"device"}` | `{}`; then events `device.schema`, `device.values` (all values), frames |
| `device.unwatch` | `{"device"}` | `{}` |
| `device.take_control` | `{"device"}` | `{}`, or error `busy` naming the holder |
| `device.release_control` | `{"device"}` | `{}` |
| `device.read` | `{"device", "ids": []}` | `{"values": {id: value}}`; empty `ids`: all |
| `device.write` | `{"device", "changes": [[id, value], ...]}` | `{"results": [{"id", "outcome", "value", "message"}], "changed": {id: value}}`; controller only |
| `device.run` | `{"device", "action", "arguments": {id: value}}` | `{"operation": "<id>"}`; controller only |
| `operation.cancel` | `{"operation"}` | `{}` |

A device id is a short string assigned by the server (`d1`, `d2`, ...). A client id is assigned at `hello` and appears in
`device.control` events.

### Events

| Event | Params |
| --- | --- |
| `device.schema` | `{"device", "schema": <schema>}` — whole schema, after watch and after every schema change |
| `device.values` | `{"device", "values": {id: value}}` — changed values only, except right after `device.schema` |
| `device.busy` | `{"device", "until": "<ISO 8601 UTC>" or null, "note"}` |
| `device.unresponsive` | `{"device", "since": "<ISO 8601 UTC>"}` |
| `device.control` | `{"device", "controller": client id or null}` |
| `device.closed` | `{"device", "reason"}` |
| `device.log` | `{"device", "level", "message"}` |
| `operation.progress` | `{"operation", "fraction" (null when unknown), "note"}` |
| `operation.done` | `{"operation", "result": {id: value}}` or `{"operation", "error": {...}}` |

## JSON encoding of model types

| Model type | JSON |
| --- | --- |
| `std::monostate` | `null` |
| `bool`, `std::int64_t`, `std::string` | boolean, number, string |
| `double` | number; NaN and infinities as the strings `"nan"`, `"inf"`, `"-inf"` |
| `std::vector<double>`, `std::vector<std::int64_t>` | array of numbers |
| `Bytes` | `{"base64": "..."}` |
| `Table` | `{"columns": [...], "rows": [[...], ...]}` |
| `Schema` and its parts | objects with the C++ field names; enums as their names (`"read_write"`, `"choice"`); empty and default fields may be omitted |

Values are decoded with the parameter's type from the schema.

## Binary frames

One binary WebSocket message per frame:

| Offset | Content |
| --- | --- |
| 0 | `uint32` little endian: length `n` of the header |
| 4 | header: `n` bytes of UTF-8 JSON |
| 4 + n, padded to a multiple of 4 | data: `float32` little endian; complex data interleaved re, im |

Header fields: `device`, `stream`, `settings_sequence`, `time` (ISO 8601 UTC), `device_sweep_count` (or null), `x`
(`{"start", "stop", "count", "unit"}` or `{"points": [...], "unit"}`), `y_unit`, `complex` (bool), `count` (points),
`provenance` ({id: value}), `complete`, `uncalibrated`, `overload`.

## Delivery

- A client receives frames of the devices it watches. Per client and stream, at most one frame waits to be sent: a newer
  frame replaces an unsent older one (latest wins). Text messages are never dropped.
- Events of one device arrive in the order they happened; a `device.values` caused by a write arrives before the write's
  response.
