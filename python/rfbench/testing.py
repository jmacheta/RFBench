"""pytest plugin: a fixture that starts a private engine with the simulated instrument and yields a connected Engine.

The fixture is `rfbench_engine`; the test asks for it by name. `rfb_executable()` says which rfb starts engines.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import time
from collections.abc import Iterator
from pathlib import Path

import pytest

import rfbench


def rfb_executable() -> str | None:
    """The rfb executable to start engines with: RFBENCH_RFB, then RFB as the CTest passes it, else the first rfb on PATH."""
    return os.environ.get("RFBENCH_RFB") or os.environ.get("RFB") or shutil.which("rfb")


@pytest.fixture
def rfbench_engine(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Iterator[rfbench.Engine]:
    """Starts `rfb serve --port 0` with its runtime, config and plugin directories in tmp_path and yields a connected Engine;
    the environment points at it, so rfbench.connect() reaches the same engine. At the end it stops the process."""
    rfb = rfb_executable()
    if rfb is None:
        pytest.skip("no rfb executable: set RFBENCH_RFB or put rfb on PATH")
    runtime = tmp_path / "run"
    runtime.mkdir(mode=0o700)
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(runtime))
    monkeypatch.setenv("XDG_CONFIG_HOME", str(tmp_path / "config"))
    monkeypatch.setenv("XDG_DATA_HOME", str(tmp_path / "data"))  # the user's own plugins stay out
    file = runtime / "rfbench" / "engine.json"
    process = subprocess.Popen([rfb, "serve", "--port", "0"], stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    try:
        deadline = time.monotonic() + 10  # the engine writes its engine file once it listens
        while not file.exists():
            if process.poll() is not None:
                raise RuntimeError(f"`{rfb} serve` exited with {process.returncode} before writing {file}")
            if time.monotonic() > deadline:
                raise RuntimeError(f"`{rfb} serve` did not write {file} within 10 s")
            time.sleep(0.02)
        with rfbench.connect() as engine:
            yield engine
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
