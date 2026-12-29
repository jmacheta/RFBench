# Building from source

## Requirements

- Linux x86_64 with GCC 16 or newer, or Windows x64 with MSVC 14.5x. Where GCC 16 is not the default compiler, configure with
  `-DCMAKE_C_COMPILER=gcc-16 -DCMAKE_CXX_COMPILER=g++-16`.
- CMake 3.30 or newer and Ninja. Dependencies are downloaded into `.cpm-cache/`.
- libusb-1.0 with development files for LibreVNA on Linux; SoapySDR for the SDR plugin (built only where CMake finds it).
- Node.js 22 or newer for the web UI; without it only a placeholder page is built.

## Build and run

```sh
git clone https://github.com/jmacheta/RFBench.git && cd RFBench
cmake --preset native-linux                  # Windows: native-windows, from a Visual Studio developer prompt
cmake --build --preset native-linux-release
./build/native-linux/Release/rfb serve
```

`cmake --workflow --preset native-linux` configures, builds and tests in one step.

## Test

```sh
ctest --preset native-linux -LE "hardware|hw_long" -j8   # everything that needs no instrument
ctest --preset native-linux -R <Suite>                   # one component
cd webui && npx vitest run && npx svelte-check           # the web UI without a browser
npx playwright install chromium                          # once, in webui/, for the browser tests
```

Tests with the label `hardware` need the instrument connected and are not run above. Sanitizer builds:
`cmake --workflow --preset native-linux-asan` and `native-linux-tsan`. A change is finished when it passes all three,
is formatted with `clang-format` and `cmake-format`, passes `cspell` and has no `clang-tidy` warnings
(`cmake/tidy-database.sh`, then `run-clang-tidy -p build/tidy '<source-dir regex>'`).

The preset `cross-windows` builds the Windows version on Linux with [msvc-wine](https://github.com/mstorsjo/msvc-wine) in
`~/.local/opt/msvc` or `MSVC_WINE`, and runs its tests under Wine with a `WINEPREFIX` of its own. Wine maps COM ports from
COM33 on to the real serial ports: a program that opens one opens a real instrument.

## Archives

In a build directory configured with `-DRFBENCH_TESTS=OFF`, `cpack -C Release` writes the archive to `package/`.
`packaging/make_deb.sh <archive>` makes a Debian package, `packaging/smoke.sh <unpacked archive>` tries an archive.
`packaging/build_sdr.sh <dir>` builds SoapySDR with its LimeSDR and PlutoSDR modules, to be added with `-DRFBENCH_SDR=<dir>`.
GPL libraries (librtlsdr, UHD) are left out of the archives.
