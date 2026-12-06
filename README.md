# RFBench

RFBench (working name) controls spectrum analyzers, real-time spectrum analyzers, SDRs and vector network analyzers from
any vendor through one measurement model. It takes measurements, analyzes them and records them with the settings that
produced them. A GUI, Python scripts and AI agents use the same API, and an instrument on another bench is reached
through a small relay next to it.

The project is at the design stage: the documents in [doc/](doc/README.md) are a draft for discussion, and the code
holds the plugin mechanism and the engine executable `rfb`.

## Build

You need Linux, CMake 3.30+, Ninja and GCC 14 or newer (C23 and C++26), for the GUI Node.js 22.18 or newer with npm, and
for SDRs SoapySDR 0.8 with its development files (`libsoapysdr-dev`), and for access from other machines OpenSSL 3
(`libssl-dev`); CMake says which parts it leaves out.

    cmake --workflow --preset native-linux

The engine lists the plugins it finds and the modules it refused:

    $ build/native-linux/Debug/bin/rfb plugins
    sim 0.0.1 /home/me/RFBench/build/native-linux/Debug/lib/rfbench/plugins/rfbench_plugin_sim.so sim

The simulated spectrum analyzer is a device like any other:

    $ rfb discover
    sim:spectrum	RFBench	Simulated spectrum analyzer		Simulated spectrum analyzer
    $ rfb sweep sim:spectrum --center 1G --span 10M --points 101 --format json

A tinySA on USB is found the same way, and a recorded session of it replays without the device:

    $ rfb discover
    tinysa:/dev/ttyACM1	tinySA	tinySA4	400	tinySA on /dev/ttyACM1
    $ rfb sweep tinysa:/dev/ttyACM1 --center 100M --span 50M --points 51
    $ rfb sweep 'tinysa:/dev/ttyACM1?record=session.jsonl' --center 100M --span 50M
    $ rfb sweep tinysa:replay=session.jsonl --center 100M --span 50M

`sweep` writes one trace with the settings the instrument applied, as CSV (the default) or JSON, to `--output <file>` or
stdout; numbers accept `100e6` and the suffixes `k`, `M`, `G`.

`watch` takes the same settings, sweeps continuously and prints a line per trace until `--count` traces or Ctrl-C:

    $ rfb watch tinysa:/dev/ttyACM1 --center 100M --span 50M --points 101 --count 2
    2026-12-05T20:22:55.203Z generation 2 points 101 peak 89.500000 MHz -75.2 dBm
    2026-12-05T20:22:56.274Z generation 2 points 101 peak 89.500000 MHz -74.7 dBm

Every device that a SoapySDR module finds is listed too, and `capture` records its IQ samples as SigMF
(`fm.sigmf-data`, `fm.sigmf-meta`), printing the power and the overflows of each second of samples:

    $ rfb discover
    soapy:driver=lime,serial=0009070602503135	Lime Microsystems	LimeSDR-USB	0009070602503135	LimeSDR-USB [USB 3.0] 9070602503135
    soapy:driver=plutosdr,uri=ip:libre.local	plutosdr	PlutoSDR		PlutoSDR #0 ip:libre.local
    $ rfb capture soapy:driver=lime,serial=0009070602503135 --center 100M --rate 10M --seconds 1 -o fm
    center 99999999 Hz, sample rate 10000000 Hz, bandwidth 10000000 Hz, gain 30.0 dB
    1.000 s  10000000 samples  power -45.4 dBFS  overflows 0
    10000000 samples, power -45.4 dBFS, overflows 0, relative fm.sigmf-meta

`serve` runs the engine's API at `ws://127.0.0.1:7350/api` until Ctrl-C (`--port 0` picks a free port) and writes the
port and an operator token to `$XDG_RUNTIME_DIR/rfbench/engine.json`, where the Python client in `python/` finds them:

    $ rfb serve
    rfb serve: ws://127.0.0.1:7350/api, token in /run/user/1000/rfbench/engine.json
    rfb serve: the GUI at http://127.0.0.1:7350/#token=5f0c…

The link opens the GUI in a browser on this machine: discover and open an instrument, take control, change its settings
and watch its live spectrum. The GUI is built when npm (Node.js 22.18 or newer) is found.

    $ pip install ./python    # websockets; NumPy makes the levels arrays
    >>> import rfbench
    >>> engine = rfbench.connect()
    >>> sa = engine.open("tinysa:/dev/ttyACM1")
    >>> sa.take_control()
    >>> sa.configure(center_hz=100e6, span_hz=50e6, points=101)
    >>> trace = sa.acquire()
    >>> trace.frequencies_hz[trace.levels.argmax()], trace.levels.max()
    >>> with sa.subscribe(max_rate_hz=10) as live:   # the instrument sweeps on, every trace arrives as a binary frame
    ...     for trace in live:
    ...         print(trace.sequence, trace.levels.max())

[python/examples/live_spectrum.ipynb](python/examples/live_spectrum.ipynb) plots the live spectrum in Jupyter.

`rfb serve --listen 0.0.0.0` serves other machines over TLS, with a certificate it makes at the first start and whose
fingerprint it prints. `rfb token create --role script --label laptop` prints a token for one, with the GUI's link
(the browser warns about the self-signed certificate) and the fingerprint that the Python client pins:
`rfbench.connect("wss://lab:7350/api", token, fingerprint="…")`.

`--plugin-path <dir>` adds a directory to the search, and `--log-level debug` shows where it looks.

## License

RFBench is licensed under the [Boost Software License 1.0](LICENSE.txt).
