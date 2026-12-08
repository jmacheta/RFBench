# Building and testing

Everything builds through the presets in `CMakePresets.json`:

| Preset | What it does |
| --- | --- |
| `native-linux` | core, plugins and unit tests (CI) |
| `native-linux-asan` | the same under ASan and UBSan (CI) |
| `native-linux-tsan` | the same under TSan (CI) |
| `x86_64-w64-mingw32` | Windows cross-compile with MinGW-w64 GCC 14 or newer, no tests; not built in CI yet |

The first three have workflow presets, for example `cmake --workflow --preset native-linux`. Executables and modules of
a configuration land in `build/<preset>/<config>/bin` and `lib`, the layout of an installation, so `rfb` finds the
plugin modules of the build tree and a test loads them from there. The test modules that `rfb` must refuse are in
`build/<preset>/tests/modules/<config>`, and the `rfb_devices` test passes that directory to `--plugin-path`.

Every target of the [plan's §1](mvp_plan.md#1-components) has its own test executable that links only it and its
dependencies (`rfbench_ut_sdk`, `rfbench_ut_transport`, `rfbench_ut_dsp`, `rfbench_ut_host`, `rfbench_ut_acquisition`,
`rfbench_ut_analysis`, plus `rfbench_ut_safety` kept separate; the drivers have `rfbench_ut_<driver>`). The CTest test
`layering` regenerates the target graph with `cmake --graphviz` and fails on a dependency that points up or is not in the
allowed list of `cmake/layering.cmake`. The common preset sets `CMAKE_VERIFY_INTERFACE_HEADER_SETS`, so the build also compiles
every exported header of every target on its own, which keeps the headers self-contained and gives clangd a compile command
for each of them; the `layering` test ignores those `*_verify_interface_header_sets` targets.

Every test runs in its own process, so the plugin registry starts empty in each. A test that needs an instrument uses
the simulated one, or, for a serial driver, a recorded session in `tests/data` replayed through the driver's address.

The JSON-RPC server and the web GUI are frozen: `RFBENCH_SERVER` is OFF by default, and with it their code is not
configured at all. With `-DRFBENCH_SERVER=ON`, the tests `rfbench_ut_server` and `rfbench_ut_security` are configured
too, and TLS, the certificate and the token store need OpenSSL 3 (`find_package(OpenSSL)`; `libssl-dev`). Without it,
the configure step says so, `rfb serve` listens on a loopback address only, accepts only the engine file's operator
token, and `rfb token` fails. `rfbench_ut_security` tests the token store and the certificate, and `rfbench_ut_server`
the TLS server with a client that pins the certificate, the roles, a remote client (from `127.0.0.2`, an address other
than the one it reaches) and the `Host` and `Origin` checks. Tests set `XDG_CONFIG_HOME` and `XDG_RUNTIME_DIR` to
directories of their own, so they never touch the user's certificate, tokens or engine file.

The SoapySDR plugin is built when `find_package(SoapySDR CONFIG)` finds SoapySDR, and the configure step says so when it
leaves the plugin out; CI installs `libsoapysdr-dev`. The build copies the Soapy profiles next to the module. The tests
of its addresses and profiles (`rfbench_ut_soapysdr`) need neither SoapySDR nor a device.

The GUI is built with `RFBENCH_SERVER=ON` when CMake also finds npm: `npm ci` installs the pinned build tools
into `gui/node_modules`, and esbuild bundles `gui/src` into `build/<preset>/<config>/share/rfbench/gui`, where `rfb serve`
finds it. The tests `gui_check` (`tsc --noEmit`) and `gui_unit` (`node --test`, the frame decoder, the axis labels, the markers and the device settings logic)
run in `gui/`, and `rfb_serve_gui_link` checks the link `rfb serve` prints; CMake adds them with the GUI.

The tests in `tests/hardware/` run only with `RFBENCH_HARDWARE=1` and carry the CTest label `hardware`
(`ctest -L hardware`); the scan of `SoapyHardware.ScansFrom70MHzTo6GHz`, about 9 minutes, carries only the label `hw_long`, since a
label is a regular expression and `hardware_long` would match `-L hardware`: run it with
`RFBENCH_HARDWARE=1 ctest --preset native-linux -L hw_long`. `rfbench_hw_soapysdr` loads the SoapySDR plugin's module, so that its profiles apply, runs on
every SoapySDR device discovered, one at a time, prints the rates, sample counts, levels, traces per second, peaks, device settings
and the effect of a gain change it measured, and skips when there is none. `RFBENCH_RECORD_DIR=<dir>` makes the tinySA test record its attenuation and device settings sessions there, which is
how `tests/data/tinysa_ultra_attenuation.jsonl` and `tinysa_ultra_settings.jsonl` were made; the other recordings were made by
opening the device with `?record=<file>` in its address and, for the abort and synchronization sessions, edited from them.
`rfbench_hw_rsa` runs on the RSA507A and nothing else: it links only the RSA plugin, so that discovery lists only the RSA, and it needs
`libRSA_API.so` (found in `/usr/local/lib`, or at `RFBENCH_RSA_API_LIBRARY`) with its udev rules. The RF input has an antenna and the tests only
receive: the tracking generator and the GNSS antenna power are never switched on, and every test closes the analyzer at its end. Run it with
`RFBENCH_HARDWARE=1 ctest --preset native-linux -L hardware -R Rsa --output-on-failure`; connecting and disconnecting take 4 s each, so the whole set
takes about two minutes. It checks the FM band (80 to 110 MHz, averaged, preamp on) for stations on the 100 kHz raster, a span of 40 MHz against one of
100 MHz, IQ at 56 to 3.5 MS/s, the IQ power against the spectrum's, the noise floor against the reference level and the preamp, the state of the
generator and the antenna power, and closing and opening again. The test of a generator tone through a cable would need `RFBENCH_RF_LOOPBACK=1` and
does not exist yet.
`rfbench_hw_librevna` needs LibreVNA-GUI and the LibreVNA, and for its generator test the LibreSDR over USB with the
LibreVNA's port 1 cabled to its input through 3 dB of attenuation; it never sets the generator above −30 dBm, gives the
engine's limit of −20 dBm, keeps the LibreSDR's gain at 10 dB and switches the output off at its end, also when it fails.
Its first test records its session, in which no output is on, to `librevna_modes.jsonl` in the build tree;
`tests/data/librevna_modes.jsonl` is that recording with the polls of a running sweep cut to two, and
`librevna_generator.jsonl` and `librevna_in_use.jsonl` are edited from it.

## Test bench

Hardware tests run on a self-hosted CI runner, an x86_64 Linux machine (the RSA API needs it) with the instruments
wired once and left in place:

```
 LibreVNA port 1 (generator) ── 4-way splitter ─┬─ RSA507A
                                                ├─ tinySA Ultra
                                                ├─ 10 dB ── LimeSDR RX2
                                                └─ 10 dB ── LibreSDR RX2
 LimeSDR TX1 ── 30 dB ── LibreSDR RX1          LibreSDR TX1 ── 30 dB ── LimeSDR RX1
 LibreVNA port 2 ── known load (S11 reference)
```

- Every instrument input stays below −10 dBm, and the engine's safety limits for the bench are set to those levels.
- The splitter's port imbalance is measured with the RSA507A when the bench is built and stored as a correction table.
- The LibreSDR is on Ethernet, every other instrument on USB.

Hardware tests live in `tests/hardware/`. Each test names the instruments it needs and is skipped when one is missing,
every run is capped in time, and a test reports measured values with the tolerance it applied. The hardware workflow
runs nightly, on demand, and on a pull request labelled `hardware`.
