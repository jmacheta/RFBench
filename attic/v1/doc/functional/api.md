# Client API

The engine's API, version 1.0, as the GUI and the API clients use it. The server that speaks it is frozen: built only
with `RFBENCH_SERVER=ON` ([the MVP plan](../development/mvp_plan.md)). The general rules (tokens, roles, TLS,
versioning policy) are in [interfaces](interfaces.md#api); this document lists the messages.

## Transport

- A WebSocket at `ws://127.0.0.1:<port>/api` (`wss://` when the engine listens on the network or with `--tls`), port
  7350 unless `rfb serve --port` says otherwise. The port, an operator token, the engine's process ID and the host local
  clients connect to (`port`, `token`, `pid`, `host`) are in `rfbench/engine.json` in the user's runtime directory
  (`$XDG_RUNTIME_DIR`, or `~/.cache` when it is unset), readable by the user only, while the engine runs; with TLS it
  also has the certificate's SHA-256 fingerprint as lowercase hexadecimal (`fingerprint`), and while the engine listens
  on the network, the URL another machine reaches it at (`network_url`).
- The same port serves the GUI over HTTP at `http://127.0.0.1:<port>/`, over HTTPS with TLS.
- Text frames carry JSON-RPC 2.0 requests, responses and notifications. Binary frames carry streamed data
  ([binary frames](#binary-frames)).
- Names carry their unit (`center_hz`, `level_dbm`); enumerations are lowercase strings (`"peak"`, `"max_hold"`); times
  are UTC nanoseconds as decimal strings (`"1764950400123456789"`), and so are sample indexes, because JSON numbers in
  a browser are exact only up to 2^53.
- A value the instrument does not know (a level accuracy, an ENBW ratio) is left out, never `NaN` or `null`.

## Session

| Method | Parameters | Result |
| --- | --- | --- |
| `session.hello` | `api` (major version the client speaks), `token`, `client` (a name for logs) | `engine` (version), `api` (`major`, `minor`), `role`, `session` (this connection's ID) |

`session.hello` is the first request; every other request before it fails with `not_authenticated`, and so does a
hello with a token that is not valid: the engine file's operator token from a remote client, a token that is not in the
token store or was revoked, or any token from an address that presented 5 tokens that are not valid in the last minute.
`role` is the token's role. A session ends
when its WebSocket closes: the engine releases the instruments it controlled, switches off their outputs, and drops
its subscriptions, markers, measurements, limit lines and reference traces. An instrument stays open until a client closes it or the engine stops.

## Plugins and instruments

| Method | Parameters | Result |
| --- | --- | --- |
| `plugins.list` | – | `plugins` (`name`, `version`, `origin`), `errors` |
| `instruments.discover` | – | `devices` (`address`, `driver`, `vendor`, `model`, `serial`, `label`), found by every driver |
| `instruments.list` | – | `instruments` (`id`, `address`, `state`, `identity`, `capabilities`, `controller` as in `control.changed`) |
| `instrument.open` | `address` | `id`, `identity` (`vendor`, `model`, `serial`, `firmware`, `options`), `capabilities` (IDs such as `"spectrum.v1"`) |
| `instrument.close` | `id` | – |
| `instrument.abort` | `id` | – |
| `control.take` | `id`, `force` (default false) | – |
| `control.release` | `id` | – |

Opening an address that is open already returns the same `id`. `state` is `open`, `busy` (a blocking call to the device is
running: open, configure, settings), `sweeping` (the instrument sweeps for subscribers or an acquire), `disconnected`, `reconnecting` or `closed`. Every method below that changes an instrument needs control of it;
reading and subscribing do not. Closing needs control too, and every client then receives `state: closed`.
`control.take` without `force` fails with `in_use` when another client has control, naming it in `data`; with `force`,
an `agent` fails with `not_permitted`, since an agent never takes an instrument from another client.
`instrument.abort` ends the running operation: the controller may abort any, another client only its own pending
requests, which fail with `aborted`.

`capabilities` lists what the instrument offers through the engine, including what the engine derives: an SDR with
`iq.v1` lists `spectrum.v1`, computed from its samples
([spectrum from IQ](instruments.md#virtual-spectrum-analyzer)).

## spectrum.v1

| Method | Parameters | Result |
| --- | --- | --- |
| `spectrum.limits` | `id` | the limits: `unit` (the level unit of the traces, `"dbm"` unless the driver says otherwise), `frequency_hz`, `span_hz`, `points`, `rbw_hz`, `rbw_values` (when the RBWs are discrete), `vbw_hz`, `reference_level_dbm`, `attenuation_db` as `{min, max}`, `attenuation_step_db`, `detectors`, `trace_modes`, `settable` (setting names), `rbw_enbw_ratio`, `sweep_time_s` and `average_count` as `{min, max}`, `points_values` (when the point counts are discrete), `triggers`, `frequency_references` |
| `spectrum.settings` | `id` | `applied`: the settings as the instrument has them now |
| `spectrum.configure` | `id`, `settings`: any of `center_hz`, `span_hz`, `start_hz`, `stop_hz`, `points`, `rbw_hz`, `rbw_auto`, `vbw_hz`, `vbw_auto`, `detector`, `trace_mode`, `average_count`, `reference_level_dbm`, `reference_level_offset_db`, `attenuation_db`, `attenuation_auto`, `preamp`, `sweep_time_s`, `sweep_time_auto`, `trigger`, `trigger_level_dbm`, `input_impedance_ohm`, `frequency_reference`, `external_reference_hz`; `dry_run` (default false) | `applied`: every setting the instrument has, as it took them |
| `spectrum.acquire` | `id`, `timeout_s` (default 30) | `trace`: `start_hz`, `stop_hz`, `levels` (array of numbers; a trace has no missing points), `unit`, `calibration`, `level_accuracy_db`, `enbw_hz`, `negative_levels` (with the `auto_peak` detector), `flags`, `start_ns`, `end_ns`, `sweep_time_s`, `applied`, `markers`, `measurements` and `limits` (the client's own), `math` (when the client's trace math applies) |
| `spectrum.subscribe` | `id`, `max_rate_hz` (default 30) | `subscription` |
| `spectrum.unsubscribe` | `subscription` | – |

Settings left out of `spectrum.configure` keep their values; `start_hz` and `stop_hz` are another way to give `center_hz`
and `span_hz`, and a value given without its `_auto` switch (`rbw_hz` without `rbw_auto`) turns the switch off. A trace from
`spectrum.acquire` was taken entirely with the settings of the last `spectrum.configure`;
when a client acquires while the instrument sweeps for subscribers, it gets the next trace of that sweep. Acquiring
needs no control: without subscribers it runs one sweep with the current settings. On a device whose capabilities
exclude each other (the LibreVNA, the tinySA as a generator), acquiring and subscribing fail with `wrong_mode` while
another mode is active; only the controller's `configure` or `settings.set` switches modes, and every client then receives
`instrument.mode_changed`. Limits are readable in every mode. A dry run needs no control. When `spectrum.acquire`
times out, the sweep keeps running and the next acquire continues it.

A subscription survives `disconnected` and `reconnecting` and resumes with the instrument; a mode switch away from its
capability or the instrument's closing ends it, and the subscriber receives `subscription.ended`. A single sweep
is `spectrum.acquire`, continuous sweeping is a subscription. A dry run checks the settings against the limits and the
safety limits and returns the values the engine expects the instrument to apply, without changing it. While at least
one client is subscribed, the instrument sweeps continuously and every subscriber receives each trace as a binary frame,
at most `max_rate_hz` times per second. A subscription is a string ID and its frames' `sequence` counts the frames sent on it from 0: a
trace dropped by the rate limit, or because the client already has 8 trace frames waiting, is no frame and has no
sequence, and answers and notifications are never dropped. `sweep_time_s` is `end_ns − start_ns` in seconds, left out when it is not positive; on a trace computed from IQ it is the time span of
the samples used. `enbw_hz` is the applied `rbw_hz` times the `rbw_enbw_ratio` of
the limits at open time, left out when either is unknown.

The engine adds the trace modes ([instruments](instruments.md#trace-modes)) to every `spectrum.v1`: `settable` has `trace_mode` and
`average_count`, `trace_modes` lists the four, `average_count` is `{min: 1, max: 1000}`, and `average_count` outside it is
`invalid_argument`. A trace's `applied` says the mode it was taken in.

On a `spectrum.v1` computed from IQ, `settable` is `center_hz`, `span_hz`, `points`, `rbw_hz`, `rbw_auto`, `detector`, `trace_mode` and
`average_count`; `span_hz` reaches across the device's tuning range, `rbw_hz` has the range of the FFT window lengths at the
current sample rate, `detectors` lists the seven it computes, and a trace's `unit` is `dbfs` with `calibration`
`relative`; the limits' `unit` is `dbfs` too, which is how a client tells such a trace. `rbw_enbw_ratio` is 1.5 / 1.44,
so that `enbw_hz` is 1.5 bins of the window ([virtual spectrum analyzer](instruments.md#virtual-spectrum-analyzer)).

## Markers and peaks

Markers belong to a client's session, one set per instrument: a GUI and a script looking at the same instrument each
have their own, and setting them needs no control. The engine computes a client's markers on every trace it sends that
client, and they arrive with it (`markers` in a trace, an empty array when the client has none). Closing the instrument
drops them.

| Method | Parameters | Result |
| --- | --- | --- |
| `markers.set` | `id`, `markers`: a list of markers, which replaces the session's list; an empty list removes them | `markers`: their values on the latest trace sent to any client, or only their names when there is none yet |
| `markers.get` | `id` | `markers`: the session's list as `markers.set` took it (empty when there is none), `values`: as the answer of `markers.set` |
| `markers.peaks` | `id`, `count` (a positive integer, default 10), `threshold` (in the trace's unit, default none), `excursion_db` (at least 0, default 6) | `peaks` (`frequency_hz`, `level`), highest first, on the latest trace sent to any client after the session's trace math; empty when there is none yet |

A marker has a `name` (`"M1"`, not empty, unique in the list), a `type` and the parameters of its type. A `reference` or
`after` names a marker that comes earlier in the list, so that the list has no cycles. `markers.set` refuses a list that
breaks a rule with `invalid_argument`, naming the marker, and keeps the old list.

| `type` | Parameters | Value |
| --- | --- | --- |
| `normal` | `frequency_hz` | `frequency_hz`, `level` of the point nearest to the frequency (no interpolation); `frequency_hz` is that point's |
| `delta` | `reference` (a marker name), `frequency_hz` | `frequency_hz`, `level` as `normal`, `delta_hz` and `delta_db` from the reference's value |
| `peak` | – | the highest point, the lowest frequency of a plateau; it follows the signal on every trace |
| `next_peak` | `after` (a marker name) | the highest peak below that marker's value, where peaks and their order are those of `markers.peaks` with the default excursion; equal levels are ordered by frequency, lowest first |
| `noise` | `frequency_hz` | `frequency_hz` of the nearest point and `level` in the trace's unit per Hz (`dBm/Hz`): the power averaged over the five points around it, divided by the trace's `enbw_hz` |
| `band_power` | `frequency_hz`, `span_hz` (positive) | `frequency_hz` as given and `level`, the channel power of the span ([measurements](#measurements-and-limit-lines)) |

A marker whose frequency is more than half a point outside the trace's span, a `delta` or `next_peak` whose other marker
has no value, a `next_peak` with no lower peak and a `noise` marker on a trace without `enbw_hz` have no `level`, as a
value that is not known is left out; a `delta` then has no `delta_hz` and `delta_db` either. A `band_power` marker whose span
leaves the trace or whose trace has no `enbw_hz` has no `level` either. A marker's value always has `name`. A peak is a local maximum that rises at least `excursion_db` above the higher of its two bases, each base being the
lowest level between the peak and the next higher point or the trace's end; the first and last point can be peaks, a
plateau is one peak at its middle, and a flat trace has none.

## Measurements and limit lines

Measurements and limit lines belong to a client's session, one list of each per instrument, like markers: setting them needs no
control, the engine computes them on every trace it sends that client (`measurements` and `limits` in a trace, empty arrays when
the client has none), and closing the instrument drops them. They are computed on the trace as the client receives it, after its
trace math, and so are its markers; the `unit`, `calibration`, `enbw_hz`, RBW and detector of that trace apply to their values.

| Method | Parameters | Result |
| --- | --- | --- |
| `measurements.set` | `id`, `measurements`: a list that replaces the session's list; an empty list removes them | `measurements`: their values on the latest trace sent to any client, or only their names when there is none yet |
| `measurements.get` | `id` | `measurements`: the list as `measurements.set` took it, `values`: as the answer of `measurements.set` |
| `limits.set` | `id`, `limits`: a list of limit lines that replaces the session's list | `limits`: their tests of the latest trace, or only their names when there is none yet |
| `limits.get` | `id` | `limits`: the list as `limits.set` took it, `values`: as the answer of `limits.set` |

A measurement has a `name` (not empty, unique in the list), a `type` and the parameters of its type; a list that breaks a rule is
refused as by `markers.set`. Frequencies are in Hz, levels and powers in the trace's unit.

| `type` | Parameters | Value |
| --- | --- | --- |
| `channel_power` | `center_hz`, `bandwidth_hz` | `power`, `density` (per Hz), `noise_floor` (the trace's noise floor over the bandwidth) and `near_noise_floor` (`power` less than 10 dB above it) |
| `obw` | `percent` (above 0 and below 100, default 99); `center_hz` and `bandwidth_hz` together, the band analyzed (default the whole trace); `x_db` (positive, default none) | `bandwidth_hz`, `start_hz` and `stop_hz` of the band that holds `percent` of the power of the band analyzed, `power` of the band analyzed; with `x_db`, `x_db_bandwidth_hz`, `x_db_start_hz` and `x_db_stop_hz` |
| `snr` | `noise_hz`; `center_hz` (default the highest point); `bandwidth_hz` (default none); `noise_bandwidth_hz` (default `bandwidth_hz`, else the trace's `enbw_hz`) | `signal`, `signal_hz`, `noise`, `snr_db` |

A value always has `name`. A measurement the trace cannot give has `error` with the reason instead of numbers: a band that leaves
the trace's span by more than half a point, or a trace without `enbw_hz` where power is integrated. The methods are described in
[measurements](measurements.md#host-implementations).

A limit line has a `name`, a `type` (`upper`: the trace must stay at or below it; `lower`: at or above it) and `points`, two or more
`{frequency_hz, level}` whose frequencies do not fall; two points at one frequency make a step. A test has `name`, `pass`,
`margin_db` and `margin_hz` (the least distance of a point to the line, negative where it fails, and its frequency; left out when no
point lies within the line's frequencies), `failed_points` and `failures`, the first 100 spans of failing points as `{start_hz,
stop_hz}`.

## Reference traces and trace math

A session keeps up to 32 reference traces per instrument by name and can subtract one from the traces of the instrument it receives.

| Method | Parameters | Result |
| --- | --- | --- |
| `references.store` | `id`, `name` | `trace`: the latest trace sent to any client, without trace math, now the reference `name` (replacing one of that name) |
| `references.get` | `id`, `name` | `trace` |
| `references.list` | `id` | `references`: the names |
| `references.delete` | `id`, `name` | – |
| `trace_math.set` | `id`, `reference` (a name, empty for none, default none), `offset_db` (default 0) | the math: `offset_db`, and `reference` when there is one |
| `trace_math.get` | `id` | the math |

With trace math, every trace of the instrument the session receives is the trace minus the reference in dB plus `offset_db`,
`negative_levels` included, and carries `math` as `trace_math.get` answers it; with a reference, its `unit` is `db`. A trace whose
frequencies or points differ from the reference's arrives without the math and without `math`. `references.store` before any
trace and an unknown name fail with `invalid_argument`; deleting the reference of the math takes it out of the math.

## Signal source and device settings

| Method | Parameters | Result |
| --- | --- | --- |
| `source.limits` | `id` | the limits: `frequency_hz`, `level_dbm` as `{min, max}` (the device's; a range is left out when the source cannot set
that setting), `max_level_dbm` (the engine's safety limit) |
| `source.settings` | `id` | `applied`: `frequency_hz`, `level_dbm`, `output_on` as the source has them |
| `source.configure` | `id`, `settings`: any of `frequency_hz`, `level_dbm`, `output_on`; `dry_run` | `applied` |
| `safety.get` | `id` | `max_output_level_dbm`, `remote_outputs` |
| `safety.set` | `id`, any of `max_output_level_dbm` (a number), `remote_outputs` (a boolean) | as `safety.get` |
| `settings.describe` | `id` | `settings`: the descriptors, `name`, `label`, `help`, `unit`, `type`, `range`, `choices`, `read_only`, `output` |
| `settings.get` | `id`, `name` | `value` |
| `settings.set` | `id`, `name`, `value` | `applied` |

`source.configure` needs control, and `source.limits` and `source.settings` do not. It fails with `safety_limit` for a
`level_dbm` above the instrument's `max_output_level_dbm`, and for `output_on: true` without `level_dbm` when the source's
level is above it or cannot be read (a device in another mode, or one whose transmit level the driver does not know in
dBm — an SDR without its profile's level fact, whose `level_dbm` then also stays out of the limits, the settings and the
`configure`s); a source that applies a level above it with the output on
has its outputs switched off, and the request fails with `safety_limit`. A level outside the device's range is
`invalid_argument`. From an `agent` or a remote client, `output_on: true` fails with `not_permitted` unless the
instrument's `remote_outputs` is true; switching off is always allowed. `data` names the `setting`. Every client receives
`source.changed` after a `source.configure` that succeeded, and after the engine switched an instrument's outputs off,
which it does when the controller releases control, another client takes it, or the controller's session ends; closing the
instrument and stopping the engine switch the outputs off in the driver. `dry_run` is `unsupported` yet. `safety.set`
needs the `operator` role on the engine's machine and no control; anyone may read `safety.get`. The limits of an
instrument start from `rfb serve --max-output-dbm` (−10 dBm without it) and `--remote-outputs`
([interfaces](interfaces.md#safety)).

A device setting that can put power on a connector (`output` in its description) is under the same role rule, and the
`agent` role may change only the device settings its token allows. Tokens allow none yet, so `settings.set` from an
`agent` fails with `not_permitted`, and so does `settings.set` of an `output` setting from a remote client unless the
instrument's `remote_outputs` is true; `data` names the `setting`.

A device setting is named `<driver>.<setting>` (`soapy.gain_db`, `tinysa.lna`). Its `type` is `bool`, `integer`,
`number`, `choice` or `text`; `range` (`{min, max}`, for `integer` and `number`) and `choices` (for `choice`) are left
out where they do not apply, and `unit` is empty without one. `value` and `applied` are a boolean, a number or a string
of that type, and are left out when the device cannot tell the value. A `read_only` setting is never set. The
descriptors can change when the instrument switches modes (`instrument.mode_changed`), so a client reads them again
then. `settings.set` needs control, takes a value of exactly the setting's type (an integer setting takes `5`, not
`5.0`), returns the value the device took, which can differ from the request, and then every client receives
`settings.changed`. It fails with `unsupported` for a name the instrument does not have, `invalid_argument` for a
read-only setting, a value of another type, a choice that is not offered or a value outside the range, and
`unsupported` for an instrument without `device_settings.v1`. A change that alters anything starts a new settings
generation of the instrument: the traces taken before it are dropped. The engine has no level for an `output` setting to
check, so it applies only the role rule to it, and the GUI shows it with a control for the controller.

## Logs

| Method | Parameters | Result |
| --- | --- | --- |
| `log.subscribe` | `level` (default `info`), `instrument` (an `id`, default all) | `subscription` |
| `log.unsubscribe` | `subscription` | – |
| `log.recent` | `instrument`, `count` (default 100) | `messages` (`time_ns`, `level`, `instrument`, `message`) |

## Notifications

| Method | Parameters |
| --- | --- |
| `instruments.changed` | `id`, `address`, `opened` (true) or closed (false) |
| `instrument.state` | `id`, `state`, `message` |
| `instrument.settings_changed` | `id`, `applied`: the instrument changed settings by itself |
| `instrument.mode_changed` | `id`, `capabilities`: those usable in the new mode |
| `settings.changed` | `id`, `name`, `value`: a client set a device setting; `value` is the one the device took |
| `source.changed` | `id`, `applied`: the source's settings after a `source.configure`, or only `output_on: false` after the engine switched the outputs off |
| `subscription.ended` | `subscription`, `reason` (`mode_changed` or `closed`) |
| `control.changed` | `id`, `controller` (`session`, `client`, `role` and `remote` of the controller, or null) |
| `log` | `subscription`, `time_ns`, `level`, `instrument` (an `id`, or null), `message` |

## Binary frames

A binary frame is a little-endian `uint32` header length (without padding), the header as UTF-8 JSON, padding with
spaces, then the data, which starts at `4 + length` rounded up to a multiple of 4. A trace frame has the header of `spectrum.acquire`'s `trace` without `levels`, plus `type: "trace"`,
`subscription`, `sequence` and `points`; its data are `points` little-endian `float32` levels, followed by `points` negative peaks when the header has
`negative_levels: true`.

## Later in 1.x

IQ blocks and streams (`iq.*`, with binary frames of samples) and the VNA's `s_parameters.*` come as minor versions;
a client checks `api.minor` before using them.

## Errors

Errors are JSON-RPC error objects. `code` is one of the codes below; `message` is for people; `data` holds details,
such as the instrument's own error text, or the setting (`setting`) and the limit that refused it. A message that is no
JSON, a request that is no JSON-RPC 2.0 request object (batches included) and an unknown method get JSON-RPC's own codes
−32700, −32600 and −32601. A method whose result is shown as – returns `null`.

| Code | Name | Meaning |
| --- | --- | --- |
| 1001 | `invalid_argument` | a value the instrument can never take, or a malformed request |
| 1002 | `unsupported` | a setting or capability the instrument does not have |
| 1003 | `timeout` | the instrument did not deliver within the timeout |
| 1004 | `aborted` | the operation was aborted |
| 1005 | `disconnected` | the instrument is gone |
| 1006 | `in_use` | the device is used by another program, or the instrument is controlled by another client |
| 1007 | `device_error` | the instrument reported an error |
| 1008 | `internal` | a fault of the driver or the engine |
| 1010 | `wrong_mode` | the capability's mode is not active on the device |
| 2001 | `not_authenticated` | no `session.hello`, or a bad token |
| 2002 | `not_permitted` | the client's role does not allow it |
| 2003 | `not_controller` | the client does not control the instrument |
| 2004 | `unknown_instrument` | no instrument with that `id` |
| 2005 | `safety_limit` | refused by a safety limit, named in `data` |
| 2006 | `unsupported_api_version` | the engine does not speak the requested major version |

## Example

```json
→ {"jsonrpc":"2.0","id":1,"method":"session.hello","params":{"api":1,"token":"…","client":"notebook"}}
← {"jsonrpc":"2.0","id":1,"result":{"engine":{"version":"0.1.0"},"api":{"major":1,"minor":0},"role":"operator","session":"s-1"}}
→ {"jsonrpc":"2.0","id":2,"method":"instrument.open","params":{"address":"tinysa:/dev/ttyACM1"}}
← {"jsonrpc":"2.0","id":2,"result":{"id":"tinysa-1","identity":{"vendor":"tinySA","model":"tinySA Ultra",…},"capabilities":["spectrum.v1","signal_source.v1","device_settings.v1"]}}
→ {"jsonrpc":"2.0","id":3,"method":"control.take","params":{"id":"tinysa-1"}}
→ {"jsonrpc":"2.0","id":4,"method":"spectrum.configure","params":{"id":"tinysa-1","settings":{"center_hz":433.92e6,"span_hz":2e6,"rbw_hz":10e3}}}
← {"jsonrpc":"2.0","id":4,"result":{"applied":{"center_hz":433.92e6,"span_hz":2e6,"rbw_hz":10.7e3,"rbw_auto":false,…}}}
→ {"jsonrpc":"2.0","id":5,"method":"markers.set","params":{"id":"tinysa-1","markers":[{"name":"M1","type":"peak"}]}}
→ {"jsonrpc":"2.0","id":6,"method":"spectrum.acquire","params":{"id":"tinysa-1"}}
← {"jsonrpc":"2.0","id":6,"result":{"trace":{"start_hz":432.92e6,"stop_hz":434.92e6,"levels":[…],"unit":"dbm","calibration":"instrument","markers":[{"name":"M1","frequency_hz":433.921e6,"level":-47.3}],…}}}
```
