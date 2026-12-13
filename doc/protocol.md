# Protocol

The server speaks one protocol to the web UI (and later to other servers). It runs over a WebSocket at `ws://<host>:<port>/ws`;
the same HTTP server serves the web UI's files at `/`. Text messages are JSON; frames of measured data are binary messages.

Protocol version: `1`. Fields not described here are ignored by both sides.

## Text messages

Request (client → server): `{"id": 7, "method": "device.write", "params": {...}}`; `id` is a client-chosen integer.
Response: `{"id": 7, "result": {...}}` or `{"id": 7, "error": {"code": "busy", "message": "...", "target": "rbw"}}`.
Event (server → client): `{"event": "device.values", "params": {...}}`.

Error `code`s are the device model's `Code` names plus `not_controller`, `no_such_device`, `bad_request`. `target` is `Error::id`. A text message that is not valid JSON or lacks `id` or `method` gets error `bad_request` with `id`
null. Times are ISO 8601 UTC with microseconds: `2026-12-08T19:10:00.123456Z`. In `device.write`, an unknown id or a value
that does not convert to the parameter's type is a result with outcome `rejected`; an integer JSON number is accepted for a
`real` parameter. An error means the
call was not carried out; a write entry the device refused is not an error but a result with `outcome` `rejected`.

`hello` is the first request of a connection; any other request before it gets `bad_request`.

### Methods

| Method | Params | Result |
| --- | --- | --- |
| `hello` | `{"client": "webui", "protocol": 1}` | `{"server": "rfbench <version>", "protocol": 1, "client": "c1", "plugins": ["tinysa", ...]}` |
| `devices.discover` | `{}` | `{"devices": [{"address", "label", "serial", "in_use", "open": bool}]}` |
| `devices.list` | `{}` | `{"devices": [{"device", "address", "label", "serial", "controller": client id or null}]}` (open devices; `serial` the text `devices.discover` gave, empty when none); both lists are sorted by plugin (the address up to `:`), then `label`, then `address`) |
| `device.open` | `{"address"}` | `{"device": "<device id>"}`; opening an open address, or another address of a device with the same plugin and serial, returns its id |
| `device.close` | `{"device"}` | `{}`; controller, or any client when nobody holds control |
| `device.watch` | `{"device", "streams": {stream id: "latest" \| "all" \| "none"}}` (`streams` optional) | `{}`; then events `device.schema`, `device.values` (all values), frames; watching again changes the choice |
| `device.unwatch` | `{"device"}` | `{}` |
| `device.take_control` | `{"device"}` | `{}`, or error `busy` naming the holder |
| `device.release_control` | `{"device"}` | `{}` |
| `device.read` | `{"device", "ids": [], "refresh": bool}` | `{"values": {id: value}}`; empty `ids`: all. The controller's reads, and `refresh: true` from anyone, read the device; other reads are answered from the server's cache |
| `device.write` | `{"device", "changes": [[id, value], ...]}` | `{"results": [{"id", "outcome", "value", "message"}], "changed": {id: value}, "settings_sequence": n}`; controller only |
| `device.run` | `{"device", "action", "arguments": {id: value}}` | `{"operation": "<id>"}`; controller only |
| `operation.cancel` | `{"operation"}` | `{}` |

A device id is a short string assigned by the server (`d1`, `d2`, ...). A client id is assigned at `hello` and appears in
`device.control` events.

- Opening does not take control and does not watch. A device stays open until `device.close` by its controller, a
  `disconnected` error, or server exit; a device without a controller may be closed by any client.
- Any client may `read`, `watch` and `devices.*`. `write`, `run` and `operation.cancel` need control; `close` needs control
  when someone holds it.
- `take_control` succeeds when nobody holds control; control is released by `release_control`, `close` or disconnect.
- `operation.progress` and `operation.done` go to the client that started the operation.
- Operation ids are strings assigned by the server (`o1`, `o2`, ...), unique per server.

### Events

| Event | Params |
| --- | --- |
| `device.schema` | `{"device", "schema": <schema>}` — whole schema, after watch and after every schema change |
| `device.values` | `{"device", "values": {id: value}, "settings_sequence": n}` — changed values only, except right after `device.schema` |
| `device.busy` | `{"device", "busy": bool, "until": "<ISO 8601 UTC>" or null (null while busy: waiting for an external event), "note"}` |
| `device.opening` | `{"address", "until": ISO 8601 or null, "fraction", "note"}` — to the client that asked to open, while `Driver::open` runs |
| `device.unresponsive` | `{"device", "since": "<ISO 8601 UTC>" or null (null: responsive again)}` |
| `device.control` | `{"device", "controller": client id or null}` |
| `device.closed` | `{"device", "reason": error object, or null when closed on request}` |
| `device.log` | `{"device", "level", "message"}` |
| `operation.progress` | `{"operation", "fraction" (null when unknown), "note"}` |
| `device.progress` | `{"device", "fraction" (null when unknown), "note"}` — sweep progress reported by `acquire` |
| `operation.done` | `{"operation", "result": {id: value}}` or `{"operation", "error": {...}}` |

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
`uncalibrated`, `overload`. Each channel holds `x.count` values (`x.count × y.count` when `y` is given).

## Delivery

- A client receives frames of the devices it watches, per stream as chosen in `device.watch`:
  - `latest` (default for `trace` streams): at most one frame waits to be sent; a newer frame replaces an unsent one.
  - `all` (served from step P8; earlier servers treat it as `latest`): a queue of up to 1024 frames; when full, the oldest
    is dropped. The relay, recorders and layer 2
    outside the server use it; a jump in `sequence` shows what was dropped.
  - `none` (default for `iq` streams): no frames.
- Text messages are never dropped. Queued `device.values` of one device are merged per id (the newest value wins).
- Text messages of one device arrive in the order they happened; a frame may arrive after text messages that happened
  later (its `settings_sequence` tells); a `device.values` caused by a write arrives before the write's
  response.
