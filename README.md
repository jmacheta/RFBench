# RFBench

RFBench controls RF measurement instruments — spectrum analyzers, SDRs, vector network analyzers and generators — from a web
browser. Every function of a device is reachable as if the user sat at it; on top of that control, RFBench plots the
measured data and adds markers, trace processing and measurements that work the same for every device.

Device support comes from plugins, one per device family, written in C++ against a small SDK. A device describes itself
(its parameters, actions and data streams), so the web UI shows each device's own functions without device-specific UI code.

## Status

The architecture in [doc/architecture.md](doc/architecture.md) is implemented; the open work is [doc/plan.md](doc/plan.md).
Linux x86_64, and Windows x64 ([building](doc/development/building_and_testing.md#windows)), which is tested under Wine only. Devices: tinySA, R&S FSH, Tektronix RSA, LibreVNA (device protocol over USB), SoapySDR receivers (LimeSDR,
LibreSDR) and the LibreCAL electronic calibration module are implemented, and the devices of another RFBench server can be used
as local ones ([doc/plugins/remote.md](doc/plugins/remote.md)); the sim plugin provides simulated devices for the tests.

## Build

```
cmake --workflow --preset native-linux      # Linux
cmake --workflow --preset native-windows    # Windows, from a Visual Studio developer prompt
```

Details: [doc/development/building_and_testing.md](doc/development/building_and_testing.md).

## License

See [LICENSE.txt](LICENSE.txt).
