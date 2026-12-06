# RFBench

RFBench (working name) controls spectrum analyzers, real-time spectrum analyzers, SDRs and vector network analyzers from
any vendor through one measurement model. It takes measurements, analyzes them and records them with the settings that
produced them. The current work is the acquisition layer of the [MVP plan](doc/development/mvp_plan.md); the JSON-RPC
server, the web GUI and the `rfb serve` and `rfb token` commands are frozen behind the CMake option `RFBENCH_SERVER`,
off by default.

The project is at the design stage: the documents in [doc/](doc/README.md) are a draft for discussion, and the code
holds the plugin mechanism and the engine executable `rfb`.

## Build

You need Linux, CMake 3.30+, Ninja and GCC 14 or newer (C23 and C++26), and for SDRs SoapySDR 0.8 with its development
files (`libsoapysdr-dev`); CMake says which parts it leaves out. Node.js 22.18 or newer with npm and OpenSSL 3
(`libssl-dev`) are needed only with `-DRFBENCH_SERVER=ON`.

    cmake --workflow --preset native-linux

`rfb devices` lists the plugins it finds and the modules it refused, then the devices the drivers discover: address,
vendor, model, serial, label. It takes no measurement.

    $ build/native-linux/Debug/bin/rfb devices
    sim      0.0.1 /home/me/RFBench/build/native-linux/Debug/lib/rfbench/plugins/rfbench_plugin_sim.so sim
    sim:spectrum	RFBench	Simulated spectrum analyzer		Simulated spectrum analyzer
    sim:iq	RFBench	Simulated IQ source		Simulated IQ source

The simulated instruments are devices like any other, and a tinySA on USB and every device a SoapySDR module finds are
discovered the same way:

    $ rfb devices
    tinysa:/dev/ttyACM1	tinySA	tinySA4	400	tinySA on /dev/ttyACM1
    soapy:driver=lime,serial=0009070602503135	Lime Microsystems	LimeSDR-USB	0009070602503135	LimeSDR-USB [USB 3.0] 9070602503135

Recording and replay of a device session is a feature of the transport and of the device addresses
(`tinysa:<port>?record=<file>`, `tinysa:replay=<file>`), so the driver's tests run on recorded sessions without the
device.

`--plugin-path <dir>` adds a directory to the search, and `--log-level debug` shows where it looks.

## License

RFBench is licensed under the [Boost Software License 1.0](LICENSE.txt).
