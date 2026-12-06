"""Client of the RFBench engine: JSON-RPC over the engine's WebSocket, found through its engine file.

    import rfbench
    with rfbench.connect() as engine:
        sa = engine.open("sim:spectrum")
        sa.take_control()
        sa.configure(center_hz=1e9, span_hz=10e6, points=101)
        trace = sa.acquire()
        with sa.subscribe(max_rate_hz=10) as live:
            for trace in live:
                print(trace.sequence, trace.levels.max())

An engine on another machine needs its URL, a token of `rfb token create` and the certificate's fingerprint that `rfb serve`
prints: rfbench.connect("wss://lab:7350/api", token, fingerprint="3f2a...").
"""

from __future__ import annotations

import collections
import hashlib
import hmac
import json
import os
import ssl
import struct
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from websockets.sync.client import connect as _connect

try:
    import numpy as _numpy
except ImportError:
    _numpy = None

API_MAJOR = 1

_ERROR_NAMES = {
    -32700: "parse_error",
    -32600: "invalid_request",
    -32601: "method_not_found",
    1001: "invalid_argument",
    1002: "unsupported",
    1003: "timeout",
    1004: "aborted",
    1005: "disconnected",
    1006: "in_use",
    1007: "device_error",
    1008: "internal",
    1010: "wrong_mode",
    2001: "not_authenticated",
    2002: "not_permitted",
    2003: "not_controller",
    2004: "unknown_instrument",
    2005: "safety_limit",
    2006: "unsupported_api_version",
}


class RfbenchError(Exception):
    """An error the engine answered with: code, its name, the message and the details in data."""

    def __init__(self, code: int, message: str, data: Any = None):
        super().__init__(f"{message} ({_ERROR_NAMES.get(code, code)})")
        self.code = code
        self.name = _ERROR_NAMES.get(code, str(code))
        self.message = message
        self.data = data


def engine_file() -> Path:
    """The engine file of the user: $XDG_RUNTIME_DIR/rfbench/engine.json, or ~/.cache/rfbench/engine.json without it."""
    runtime = os.environ.get("XDG_RUNTIME_DIR", "")
    base = Path(runtime) if os.path.isabs(runtime) else Path.home() / ".cache"
    return base / "rfbench" / "engine.json"


@dataclass
class Trace:
    """A trace with the settings it was taken with; levels are a NumPy array when NumPy is installed."""

    start_hz: float
    stop_hz: float
    levels: Any
    unit: str
    calibration: str
    flags: list[str]
    start_ns: int
    end_ns: int
    applied: dict[str, Any]
    level_accuracy_db: float | None = None
    enbw_hz: float | None = None
    sequence: int | None = None  # of a trace streamed by a subscription
    markers: list[dict[str, Any]] = field(default_factory=list)  # this client's markers with their values on this trace
    measurements: list[dict[str, Any]] = field(default_factory=list)  # this client's measurements with their values on this trace
    limits: list[dict[str, Any]] = field(default_factory=list)  # this client's limit lines with their tests of this trace
    math: dict[str, Any] | None = None  # this client's trace math when it applied: offset_db and the reference subtracted

    @property
    def frequencies_hz(self) -> Any:
        """The frequency of each point, equally spaced from start_hz to stop_hz."""
        count = len(self.levels)
        if _numpy is not None:
            return _numpy.linspace(self.start_hz, self.stop_hz, count)
        step = (self.stop_hz - self.start_hz) / (count - 1) if count > 1 else 0.0
        return [self.start_hz + point * step for point in range(count)]


def _trace(header: dict[str, Any], levels: Any) -> Trace:
    """Makes a Trace from the fields of a trace (the answer of acquire, or the header of a binary frame) and its levels."""
    return Trace(
        start_hz=header["start_hz"],
        stop_hz=header["stop_hz"],
        levels=_numpy.asarray(levels, dtype=float) if _numpy is not None else list(levels),
        unit=header["unit"],
        calibration=header["calibration"],
        flags=header["flags"],
        start_ns=int(header["start_ns"]),
        end_ns=int(header["end_ns"]),
        applied=header["applied"],
        level_accuracy_db=header.get("level_accuracy_db"),
        enbw_hz=header.get("enbw_hz"),
        sequence=header.get("sequence"),
        markers=header.get("markers", []),
        measurements=header.get("measurements", []),
        limits=header.get("limits", []),
        math=header.get("math"),
    )


def _decode_frame(frame: bytes) -> tuple[str, Trace]:
    """Decodes a binary trace frame: header length, JSON header padded to 4 bytes, float32 levels; returns its subscription and trace."""
    (length,) = struct.unpack_from("<I", frame)
    header = json.loads(frame[4 : 4 + length])
    data = (4 + length + 3) // 4 * 4
    levels = struct.unpack_from(f"<{header['points']}f", frame, data)
    return header["subscription"], _trace(header, levels)


class Subscription:
    """The live traces of an instrument: iterate for Trace objects, leave the with block (or close()) to unsubscribe.

    Iteration ends when the engine ends the subscription (the instrument was closed); reason then says why.
    """

    def __init__(self, engine: Engine, id: str):
        self.engine = engine
        self.id = id
        self.reason: str | None = None  # why the engine ended it
        self._traces: collections.deque[Trace] = collections.deque(maxlen=100)  # the oldest go when the caller is slow

    def __iter__(self) -> Subscription:
        return self

    def __next__(self) -> Trace:
        """The next trace; blocks until it arrives."""
        while not self._traces:
            if self.reason is not None or self.id not in self.engine._subscriptions:
                raise StopIteration
            self.engine._read()
        return self._traces.popleft()

    def close(self) -> None:
        """Unsubscribes; does nothing when the engine ended the subscription already."""
        if self.id in self.engine._subscriptions:
            self.engine.call("spectrum.unsubscribe", subscription=self.id)
            self.engine._subscriptions.pop(self.id, None)

    def __enter__(self) -> Subscription:
        return self

    def __exit__(self, *exception: object) -> None:
        self.close()


class Measure:
    """The measurements of an instrument: call it with one measurement dict, or use channel_power, obw and snr."""

    def __init__(self, instrument: Instrument):
        self.instrument = instrument

    def __call__(self, measurement: dict[str, Any], timeout_s: float = 30) -> dict[str, Any]:
        """Runs one measurement on the next trace with the current settings and returns its value with the trace's unit, calibration,
        RBW, ENBW and detector; raises RfbenchError when the trace cannot give it. The session's measurement list stays as it was."""
        kept = self.instrument.measurements()["measurements"]
        self.instrument.set_measurements([{**measurement, "name": "measure"}])
        try:
            trace = self.instrument.acquire(timeout_s)
        finally:
            self.instrument.set_measurements(kept)
        (value,) = trace.measurements
        if "error" in value:
            raise RfbenchError(1001, value["error"], {"measurement": measurement})
        del value["name"]
        context = {"unit": trace.unit, "calibration": trace.calibration, "enbw_hz": trace.enbw_hz}
        context.update({key: trace.applied[key] for key in ("rbw_hz", "detector") if key in trace.applied})
        return {**value, **context}

    def channel_power(self, center_hz: float, bandwidth_hz: float) -> dict[str, Any]:
        """The power in a band of the next trace: power, density (per Hz), noise_floor and near_noise_floor."""
        return self({"type": "channel_power", "center_hz": center_hz, "bandwidth_hz": bandwidth_hz})

    def obw(self, percent: float = 99, center_hz: float | None = None, bandwidth_hz: float | None = None, x_db: float | None = None) -> dict[str, Any]:
        """The occupied bandwidth of the next trace, or of a band of it: bandwidth_hz, start_hz, stop_hz and power, and with x_db the
        x_db_bandwidth_hz, x_db_start_hz and x_db_stop_hz."""
        given = {"center_hz": center_hz, "bandwidth_hz": bandwidth_hz, "x_db": x_db}
        return self({"type": "obw", "percent": percent, **{key: value for key, value in given.items() if value is not None}})

    def snr(self, noise_hz: float, center_hz: float | None = None, bandwidth_hz: float | None = None, noise_bandwidth_hz: float | None = None) -> dict[str, Any]:
        """The signal at center_hz (the highest point without it), over its bandwidth when given, against the noise around noise_hz:
        signal, signal_hz, noise and snr_db."""
        given = {"center_hz": center_hz, "bandwidth_hz": bandwidth_hz, "noise_bandwidth_hz": noise_bandwidth_hz}
        return self({"type": "snr", "noise_hz": noise_hz, **{key: value for key, value in given.items() if value is not None}})


class Instrument:
    """An open instrument of the engine."""

    def __init__(self, engine: Engine, opened: dict[str, Any]):
        self.engine = engine
        self.id: str = opened["id"]
        self.identity: dict[str, str] = opened["identity"]
        self.capabilities: list[str] = opened["capabilities"]
        self.measure = Measure(self)  # the measurements: measure.channel_power(...) and the like, or measure(dict) for a generic one

    def take_control(self, force: bool = False) -> None:
        self.engine.call("control.take", id=self.id, force=force)

    def release_control(self) -> None:
        self.engine.call("control.release", id=self.id)

    def limits(self) -> dict[str, Any]:
        return self.engine.call("spectrum.limits", id=self.id)

    def settings(self) -> dict[str, Any]:
        """The settings as the instrument has them."""
        return self.engine.call("spectrum.settings", id=self.id)["applied"]

    def configure(self, **settings: Any) -> dict[str, Any]:
        """Applies settings such as center_hz=1e9, span_hz=10e6; returns every setting as the instrument took it."""
        return self.engine.call("spectrum.configure", id=self.id, settings=settings)["applied"]

    def device_settings(self) -> list[dict[str, Any]]:
        """The descriptors of the device settings: name, label, help, unit, type (bool, integer, number, choice, text), range and
        choices where they apply, read_only and output."""
        return self.engine.call("settings.describe", id=self.id)["settings"]

    def get_device_setting(self, name: str) -> Any:
        """The value of a device setting such as "soapy.gain_db"; None when the device cannot tell it."""
        return self.engine.call("settings.get", id=self.id, name=name).get("value")

    def set_device_setting(self, name: str, value: Any) -> Any:
        """Sets a device setting, which needs control; returns the value the device took."""
        return self.engine.call("settings.set", id=self.id, name=name, value=value).get("applied")

    def source_limits(self) -> dict[str, Any]:
        """The signal source's limits: frequency_hz and level_dbm as {min, max}, and max_level_dbm, the engine's safety limit."""
        return self.engine.call("source.limits", id=self.id)

    def source_settings(self) -> dict[str, Any]:
        """The signal source's settings: frequency_hz, level_dbm, output_on."""
        return self.engine.call("source.settings", id=self.id)["applied"]

    def configure_source(self, **settings: Any) -> dict[str, Any]:
        """Sets the signal source, e.g. frequency_hz=433.92e6, level_dbm=-40, output_on=True, which needs control; a level above the
        safety limit fails with safety_limit. Returns the source's settings as it took them."""
        return self.engine.call("source.configure", id=self.id, settings=settings)["applied"]

    def outputs_off(self) -> dict[str, Any]:
        """Switches the signal source's output off; returns its settings."""
        return self.configure_source(output_on=False)

    def safety(self) -> dict[str, Any]:
        """The safety limits: max_output_level_dbm and remote_outputs."""
        return self.engine.call("safety.get", id=self.id)

    def set_safety(self, max_output_level_dbm: float | None = None, remote_outputs: bool | None = None) -> dict[str, Any]:
        """Changes the safety limits, which only a local operator may; returns them."""
        params = {k: v for k, v in (("max_output_level_dbm", max_output_level_dbm), ("remote_outputs", remote_outputs)) if v is not None}
        return self.engine.call("safety.set", id=self.id, **params)

    def acquire(self, timeout_s: float = 30) -> Trace:
        """Takes the next trace of the current settings."""
        trace = self.engine.call("spectrum.acquire", id=self.id, timeout_s=timeout_s)["trace"]
        return _trace(trace, trace["levels"])

    def set_markers(self, markers: list[dict[str, Any]]) -> list[dict[str, Any]]:
        """Replaces this session's markers, e.g. [{"name": "M1", "type": "peak"}, {"name": "M2", "type": "delta", "reference": "M1",
        "frequency_hz": 101e6}]; needs no control. Returns their values on the latest trace, and every trace has them from now on."""
        return self.engine.call("markers.set", id=self.id, markers=markers)["markers"]

    def markers(self) -> dict[str, list[dict[str, Any]]]:
        """This session's marker list as set, under "markers", and its values on the latest trace, under "values"."""
        return self.engine.call("markers.get", id=self.id)

    def peaks(self, count: int = 10, threshold: float | None = None, excursion_db: float = 6) -> list[dict[str, float]]:
        """The peaks of the latest trace, highest first, as dicts with frequency_hz and level; threshold is in the trace's unit."""
        params = {} if threshold is None else {"threshold": threshold}
        return self.engine.call("markers.peaks", id=self.id, count=count, excursion_db=excursion_db, **params)["peaks"]

    def set_measurements(self, measurements: list[dict[str, Any]]) -> list[dict[str, Any]]:
        """Replaces this session's measurements, e.g. [{"name": "C1", "type": "channel_power", "center_hz": 89.4e6, "bandwidth_hz": 200e3}];
        needs no control. Returns their values on the latest trace, and every trace has them from now on."""
        return self.engine.call("measurements.set", id=self.id, measurements=measurements)["measurements"]

    def measurements(self) -> dict[str, list[dict[str, Any]]]:
        """This session's measurement list as set, under "measurements", and its values on the latest trace, under "values"."""
        return self.engine.call("measurements.get", id=self.id)

    def set_limits(self, limits: list[dict[str, Any]]) -> list[dict[str, Any]]:
        """Replaces this session's limit lines, e.g. [{"name": "L1", "type": "upper", "points": [{"frequency_hz": 88e6, "level": -40},
        {"frequency_hz": 108e6, "level": -40}]}]; returns their tests of the latest trace, and every trace has them from now on."""
        return self.engine.call("limits.set", id=self.id, limits=limits)["limits"]

    def limit_lines(self) -> dict[str, list[dict[str, Any]]]:
        """This session's limit lines as set, under "limits", and their tests of the latest trace, under "values"."""
        return self.engine.call("limits.get", id=self.id)

    def store_reference(self, name: str) -> Trace:
        """Keeps the latest trace as this session's reference trace name, and returns it."""
        trace = self.engine.call("references.store", id=self.id, name=name)["trace"]
        return _trace(trace, trace["levels"])

    def reference(self, name: str) -> Trace:
        trace = self.engine.call("references.get", id=self.id, name=name)["trace"]
        return _trace(trace, trace["levels"])

    def references(self) -> list[str]:
        return self.engine.call("references.list", id=self.id)["references"]

    def delete_reference(self, name: str) -> None:
        self.engine.call("references.delete", id=self.id, name=name)

    def set_trace_math(self, reference: str | None = None, offset_db: float = 0) -> dict[str, Any]:
        """Subtracts a reference trace in dB from this session's traces and adds offset_db; set_trace_math() switches it off."""
        return self.engine.call("trace_math.set", id=self.id, reference=reference or "", offset_db=offset_db)

    def subscribe(self, max_rate_hz: float = 30) -> Subscription:
        """Starts the stream of traces, at most max_rate_hz per second; works with `with` and `for`, and needs no control."""
        subscription = self.engine.call("spectrum.subscribe", id=self.id, max_rate_hz=max_rate_hz)["subscription"]
        return self.engine._add_subscription(subscription)

    def abort(self) -> None:
        self.engine.call("instrument.abort", id=self.id)

    def close(self) -> None:
        """Closes the instrument for every client; needs control."""
        self.engine.call("instrument.close", id=self.id)


class Engine:
    """A session with the engine. Notifications that arrive while waiting for an answer collect in notifications."""

    def __init__(self, url: str, token: str, client: str = "python", fingerprint: str | None = None):
        context = None
        if url.startswith("wss://"):
            context = ssl.create_default_context()  # without a fingerprint, the certificate must chain to a trusted CA
            if fingerprint is not None:
                context.check_hostname = False
                context.verify_mode = ssl.CERT_NONE  # the fingerprint decides, before the token is sent
        elif fingerprint is not None:
            raise ValueError("a fingerprint needs a wss:// URL")
        # entered by hand: the connection lives as long as this object, which close() or a with block ends
        self._socket = _connect(url, max_size=None, ssl=context).__enter__()
        if fingerprint is not None:
            presented = hashlib.sha256(self._socket.socket.getpeercert(binary_form=True)).hexdigest()
            if not hmac.compare_digest(presented, fingerprint.replace(":", "").lower()):
                self._socket.close()
                raise ssl.SSLCertVerificationError(f"the engine's certificate has the fingerprint {presented}, not the pinned one")
        self._last_id = 0
        self.notifications: collections.deque[dict[str, Any]] = collections.deque(maxlen=1000)
        self._subscriptions: dict[str, Subscription] = {}
        hello = self.call("session.hello", api=API_MAJOR, token=token, client=client)
        self.session: str = hello["session"]
        self.role: str = hello["role"]
        self.version: str = hello["engine"]["version"]

    def call(self, method: str, **params: Any) -> Any:
        """Calls a method and returns its result; raises RfbenchError when the engine refuses it."""
        self._last_id += 1
        self._socket.send(json.dumps({"jsonrpc": "2.0", "id": self._last_id, "method": method, "params": params}))
        while True:
            message = self._read()
            if message is not None and message["id"] == self._last_id:
                if "error" in message:
                    error = message["error"]
                    raise RfbenchError(error["code"], error["message"], error.get("data"))
                return message["result"]

    def _read(self) -> dict[str, Any] | None:
        """Reads one message and routes it: a trace frame to its subscription, a notification to notifications (and
        subscription.ended to its subscription); returns the message when it is an answer."""
        message = self._socket.recv()
        if isinstance(message, bytes):
            id, trace = _decode_frame(message)
            if (subscription := self._subscriptions.get(id)) is not None:  # not a frame sent before the unsubscribe took effect
                subscription._traces.append(trace)
            return None
        message = json.loads(message)
        if "id" in message:
            return message
        self.notifications.append(message)
        if message.get("method") == "subscription.ended":
            ended = self._subscriptions.pop(message["params"]["subscription"], None)
            if ended is not None:
                ended.reason = message["params"]["reason"]
        return None

    def _add_subscription(self, id: str) -> Subscription:
        self._subscriptions[id] = subscription = Subscription(self, id)
        return subscription

    def discover(self) -> list[dict[str, str]]:
        return self.call("instruments.discover")["devices"]

    def instruments(self) -> list[dict[str, Any]]:
        return self.call("instruments.list")["instruments"]

    def open(self, address: str) -> Instrument:
        """Opens an instrument, or returns the one open at that address already."""
        return Instrument(self, self.call("instrument.open", address=address))

    def instrument(self, id: str) -> Instrument:
        """The instrument with this id that the engine has open already, taken from instruments.list without opening it again, so a
        script can observe an instrument another client controls. Raises RfbenchError with unknown_instrument when none has that id."""
        for opened in self.instruments():
            if opened["id"] == id:
                return Instrument(self, opened)
        raise RfbenchError(2004, f"no open instrument has the id {id}")

    def close(self) -> None:
        """Ends the session; the engine releases the instruments it controlled."""
        self._socket.close()

    def __enter__(self) -> Engine:
        return self

    def __exit__(self, *exception: object) -> None:
        self.close()


def connect(
    target: str | os.PathLike[str] | None = None, token: str | None = None, *, fingerprint: str | None = None, client: str = "python"
) -> Engine:
    """Connects and says hello: to the engine that an engine file names (engine_file() by default), or to a URL such as
    wss://lab:7350/api with a token. fingerprint pins the engine's certificate by its SHA-256, as rfb serve prints it."""
    if isinstance(target, str) and target.startswith(("ws://", "wss://")):
        if token is None:
            raise ValueError("connecting to a URL needs a token")
        return Engine(target, token, client, fingerprint)
    description = json.loads(Path(target or engine_file()).read_text())
    pinned = description.get("fingerprint")
    url = f"{'wss' if pinned else 'ws'}://{description.get('host', '127.0.0.1')}:{description['port']}/api"
    return Engine(url, description["token"], client, pinned)
