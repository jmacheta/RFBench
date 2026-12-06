"""The client against `rfb serve` with the sim plugin; the engine fixture comes from rfbench.testing, the tls one starts its own."""

import json
import ssl
import subprocess

import pytest

import rfbench
from rfbench.testing import rfb_executable, rfbench_engine  # noqa: F401 — the fixture reaches the tests below by its name


def _mean(levels):
    return sum(levels) / len(levels)


@pytest.fixture
def tls_engine(tmp_path, monkeypatch):
    """Runs `rfb serve --port 0 --tls` with its runtime, config and plugin directories in tmp_path; yields its engine file's content."""
    rfb = rfb_executable()
    if rfb is None:
        pytest.skip("no rfb executable: set RFBENCH_RFB or put rfb on PATH")
    runtime = tmp_path / "run"
    runtime.mkdir(mode=0o700)
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime))
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path / "config"))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "data"))
    with subprocess.Popen([rfb, "serve", "--port", "0", "--tls"], stdout=subprocess.PIPE, text=True) as process:
        try:
            if "wss://127.0.0.1:" not in process.stdout.readline():
                pytest.skip("this rfb is built without TLS")
            assert (tmp_path / "config" / "rfbench" / "key.pem").stat().st_mode & 0o777 == 0o600
            yield json.loads((runtime / "rfbench" / "engine.json").read_text())
        finally:
            process.terminate()
            process.wait(timeout=30)


def _rfb(*args):
    return subprocess.run([rfb_executable(), *args], capture_output=True, text=True, check=True).stdout


def test_the_fixture_starts_a_private_engine(rfbench_engine):
    assert rfbench_engine.role == "operator"
    assert rfbench_engine.instruments() == []
    assert rfbench_engine.open("sim:spectrum").acquire().levels.size > 1


def test_pins_the_certificate_of_an_engine_with_tls(tls_engine):
    url = f"wss://127.0.0.1:{tls_engine['port']}/api"
    with rfbench.connect() as local:  # the engine file names the URL and the fingerprint
        assert local.role == "operator"
        local.open("sim:spectrum").acquire()
    token = _rfb("token", "create", "--role", "script", "--label", "notebook").splitlines()[0]
    assert _rfb("token", "list") == "notebook\tscript\n"
    fingerprint = tls_engine["fingerprint"]
    colons = ":".join(fingerprint[i : i + 2] for i in range(0, len(fingerprint), 2)).upper()
    with rfbench.connect(url, token, fingerprint=colons) as script:
        assert script.role == "script"
    with pytest.raises(ssl.SSLCertVerificationError):
        rfbench.connect(url, token, fingerprint="00" * 32)
    with pytest.raises(ssl.SSLCertVerificationError):
        rfbench.connect(url, token)  # no CA vouches for the engine's own certificate
    _rfb("token", "revoke", "notebook")
    with pytest.raises(rfbench.RfbenchError) as refused:
        rfbench.connect(url, token, fingerprint=fingerprint)
    assert refused.value.name == "not_authenticated"


def test_acquires_a_trace_of_the_sim(rfbench_engine):
    sa = rfbench_engine.open("sim:spectrum")
    assert sa.id == "sim-1"
    assert "spectrum.v1" in sa.capabilities
    sa.take_control()
    applied = sa.configure(center_hz=1e9, span_hz=10e6, points=101)
    assert applied["points"] == 101
    trace = sa.acquire()
    assert len(trace.levels) == 101
    frequencies = trace.frequencies_hz
    assert frequencies[0] == 995e6 and frequencies[-1] == 1005e6
    peak = max(range(len(trace.levels)), key=lambda point: trace.levels[point])
    assert frequencies[peak] == 1e9  # the sim's tone
    sa.close()
    assert rfbench_engine.instruments() == []


def test_trace_modes_are_set_with_configure(rfbench_engine):
    sa = rfbench_engine.open("sim:spectrum")
    sa.take_control()
    assert "max_hold" in sa.limits()["trace_modes"]
    applied = sa.configure(trace_mode="average", average_count=4)
    assert (applied["trace_mode"], applied["average_count"]) == ("average", 4)
    assert sa.acquire().applied["trace_mode"] == "average"
    with pytest.raises(rfbench.RfbenchError):
        sa.configure(trace_mode="average", average_count=0)


def test_refusals_raise_with_the_code(rfbench_engine):
    with rfbench.connect() as other:
        sa = rfbench_engine.open("sim:spectrum")
        sa.take_control()
        with pytest.raises(rfbench.RfbenchError) as refused:
            other.open("sim:spectrum").configure(points=101)
        assert refused.value.name == "not_controller"
        with pytest.raises(rfbench.RfbenchError) as refused:
            rfbench_engine.open("sim:nothing")
        assert refused.value.code == 1001


def test_engine_instrument_observes_an_instrument_another_client_controls(rfbench_engine):
    with rfbench.connect() as controller:
        sa = controller.open("sim:spectrum")
        sa.take_control()
        sa.configure(center_hz=1e9, span_hz=10e6, points=101)
        watched = rfbench_engine.instrument(sa.id)  # from instruments.list, without opening the instrument again
        assert watched.id == sa.id and watched.identity == sa.identity and "spectrum.v1" in watched.capabilities
        assert len(watched.acquire().levels) == 101
        with pytest.raises(rfbench.RfbenchError) as refused:
            watched.configure(points=51)
        assert refused.value.name == "not_controller"
        with pytest.raises(rfbench.RfbenchError) as refused:
            rfbench_engine.instrument("sim-9")
        assert refused.value.name == "unknown_instrument"


def test_subscribing_streams_traces_between_calls(rfbench_engine):
    sa = rfbench_engine.open("sim:spectrum")
    sa.take_control()
    sa.configure(center_hz=1e9, span_hz=10e6, points=101)
    with sa.subscribe(max_rate_hz=100) as live:
        traces = [next(live) for _ in range(3)]
        assert sa.settings()["points"] == 101  # an answer between frames
        assert [trace.sequence for trace in traces] == [0, 1, 2]
        assert all(len(trace.levels) == 101 and trace.enbw_hz is not None for trace in traces)
        assert traces[0].frequencies_hz[0] == 995e6
    assert rfbench_engine.instruments()[0]["id"] == sa.id  # the stream is over and the session goes on
    sa.close()


def test_a_closed_instrument_ends_the_iteration(rfbench_engine):
    sa = rfbench_engine.open("sim:spectrum")
    sa.take_control()
    live = sa.subscribe()
    next(live)
    sa.close()
    list(live)  # what arrived before the end, then it stops
    assert live.reason == "closed"


def test_markers_follow_the_tone_and_peaks_list_it(rfbench_engine):
    with rfbench.connect() as other:
        sa = rfbench_engine.open("sim:spectrum")
        sa.take_control()
        sa.configure(center_hz=1e9, span_hz=10e6, points=101)
        assert sa.peaks() == []  # no trace yet
        values = other.open("sim:spectrum").set_markers(  # needs no control
            [
                {"name": "M1", "type": "peak"},
                {"name": "M2", "type": "delta", "reference": "M1", "frequency_hz": 1.002e9},
                {"name": "M3", "type": "noise", "frequency_hz": 1.003e9},
            ]
        )
        assert [value["name"] for value in values] == ["M1", "M2", "M3"]
        restored = other.open("sim:spectrum").markers()
        assert [marker["name"] for marker in restored["markers"]] == ["M1", "M2", "M3"]
        assert restored["markers"][1]["reference"] == "M1"
        assert rfbench_engine.open("sim:spectrum").markers() == {"markers": [], "values": []}
        trace = other.open("sim:spectrum").acquire()
        by_name = {marker["name"]: marker for marker in trace.markers}
        assert by_name["M1"]["frequency_hz"] == 1e9
        assert by_name["M2"]["delta_hz"] == 2e6 and by_name["M2"]["delta_db"] < -30
        assert by_name["M3"]["level"] < -100
        assert rfbench_engine.open("sim:spectrum").acquire().markers == []  # markers belong to the session that set them
        with other.open("sim:spectrum").subscribe(max_rate_hz=100) as live:
            assert [marker["name"] for marker in next(live).markers] == ["M1", "M2", "M3"]
        peaks = sa.peaks(count=3, threshold=-60, excursion_db=10)
        assert [peak["frequency_hz"] for peak in peaks] == [1e9]
        with pytest.raises(rfbench.RfbenchError) as refused:
            sa.set_markers([{"name": "M1", "type": "delta", "frequency_hz": 1e9}])
        assert refused.value.name == "invalid_argument"


def test_measurements_limit_lines_and_trace_math(rfbench_engine):
    sa = rfbench_engine.open("sim:spectrum")
    sa.take_control()
    sa.configure(center_hz=1e9, span_hz=10e6, points=101)
    assert not hasattr(sa, "channel_power")  # the measurements live on sa.measure now
    power = sa.measure.channel_power(center_hz=1e9, bandwidth_hz=1e6)
    assert abs(power["power"] + 30) < 3 and not power["near_noise_floor"]
    assert power["unit"] == "dbm" and power["calibration"] == "instrument" and power["enbw_hz"] > 0
    generic = sa.measure({"type": "channel_power", "center_hz": 1e9, "bandwidth_hz": 1e6})
    assert abs(generic["power"] + 30) < 3 and generic["unit"] == "dbm"
    assert sa.measure.obw(x_db=20)["bandwidth_hz"] < 0.5e6
    assert sa.measure.snr(noise_hz=1.003e9)["snr_db"] > 40
    with pytest.raises(rfbench.RfbenchError) as refused:
        sa.measure.channel_power(center_hz=1.006e9, bandwidth_hz=1e6)
    assert "leaves" in refused.value.message
    assert sa.measurements()["measurements"] == []
    sa.set_limits([{"name": "L1", "type": "upper", "points": [{"frequency_hz": 0.99e9, "level": -50}, {"frequency_hz": 1.01e9, "level": -50}]}])
    assert sa.acquire().limits[0]["pass"] is False
    sa.store_reference("R1")
    assert sa.references() == ["R1"]
    sa.set_trace_math("R1", offset_db=10)
    trace = sa.acquire()
    assert trace.unit == "db" and trace.math == {"offset_db": 10, "reference": "R1"}
    assert abs(trace.levels[50] - 10) < 1
    sa.set_trace_math()
    assert sa.acquire().unit == "dbm"


def test_device_settings_are_described_set_and_announced(rfbench_engine):
    with rfbench.connect() as other:
        sa = rfbench_engine.open("sim:spectrum")
        assert "device_settings.v1" in sa.capabilities
        by_name = {setting["name"]: setting for setting in sa.device_settings()}
        assert by_name["sim.noise_figure_db"]["unit"] == "dB"
        assert by_name["sim.noise_figure_db"]["range"] == {"min": 0, "max": 40}
        assert by_name["sim.window"]["choices"] == ["hann", "flat_top", "rectangular"]
        assert by_name["sim.temperature_c"]["read_only"] and by_name["sim.output_on"]["output"]
        assert sa.get_device_setting("sim.tone_on") is True
        with pytest.raises(rfbench.RfbenchError) as refused:
            sa.set_device_setting("sim.noise_figure_db", 20)  # needs control
        assert refused.value.name == "not_controller"
        sa.take_control()
        sa.configure(center_hz=1e9, span_hz=10e6, points=101)
        quiet = _mean(sa.acquire().levels)
        assert sa.set_device_setting("sim.noise_figure_db", 20) == 20
        assert sa.get_device_setting("sim.noise_figure_db") == 20
        assert _mean(sa.acquire().levels) - quiet == pytest.approx(20, abs=3)
        other.open("sim:spectrum").settings()  # reads what arrived
        announced = [n["params"] for n in other.notifications if n["method"] == "settings.changed"]
        assert announced == [{"id": sa.id, "name": "sim.noise_figure_db", "value": 20}]
        with pytest.raises(rfbench.RfbenchError) as refused:
            sa.set_device_setting("sim.temperature_c", 30)
        assert refused.value.name == "invalid_argument"
