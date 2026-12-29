# Building and testing

## Requirements

Linux x86_64, GCC 16 or newer for the C++26 contracts ([conventions](conventions.md#contracts)); where it is not the default compiler,
configure with `-DCMAKE_C_COMPILER=gcc-16 -DCMAKE_CXX_COMPILER=g++-16`. CMake ≥ 3.30, Ninja. The `librevna` plugin needs libusb-1.0 with its development files, found
through `pkg-config`; the `soapy` plugin is built only where CMake finds the SoapySDR package. The web UI needs Node.js ≥ 22 (with an older one or
none only a placeholder page is built), and its end-to-end tests need Playwright's Chromium, installed once with `npx playwright install chromium`
in `webui/`. Dependencies are fetched by CPM into `.cpm-cache/`;
a package one project uses is declared in that project's `CMakeLists.txt`, one several use in `cmake/requirements.cmake` ([architecture §Project layout](../architecture.md#project-layout)).

## Commands

| Task | Command |
| --- | --- |
| configure, build and test (Debug) | `cmake --workflow --preset native-linux` |
| build only | `cmake --build --preset native-linux-debug` |
| unit tests | `ctest --preset native-linux -LE "hardware|hw_long" -j8` |
| one component's tests | `ctest --preset native-linux -R <TestSuite>` |
| sanitizers | `cmake --workflow --preset native-linux-asan`, `cmake --workflow --preset native-linux-tsan` |
| formatting | `git ls-files '*.cpp' '*.hpp' \| xargs clang-format -i`; `git ls-files '*CMakeLists.txt' '*.cmake' \| grep -v CPM.cmake \| xargs cmake-format -c .cmake-format -i` |
| spelling | `npx cspell@10.7.0 lint --config .cspell.yml --no-progress "**"` |
| clang-tidy, one project | `cmake/tidy-database.sh`, then `run-clang-tidy -p build/tidy '<source-dir regex>'`, e.g. `'plugins/sim'` (no warnings are allowed: [conventions](conventions.md#style-checks)) |
| hardware tests | see [hardware bench](hardware_bench.md) |
| cppcheck (optional) | `cmake --build --preset native-linux-debug --target static_analysis`; the target exists when cppcheck is installed (`cmake/static_analysis.cmake`) |
| run the server with its log | `build/<preset>/<Config>/rfb serve --log-level debug` ([server logging](../server.md#logging)) |

Build trees are `build/<preset>/`. A finished change passes all three presets: `native-linux`, `-asan`, `-tsan`.

## Windows

Windows x64 with MSVC 14.5x (`/std:c++latest`), CMake ≥ 3.30 and Ninja, from a Visual Studio developer prompt:
`cmake --workflow --preset native-windows`. The `librevna` plugin's libusb is built from source (CPM, libusb-cmake); the
`soapy` plugin is built only where CMake finds SoapySDR, and the `rsa` plugin loads `RSA_API.dll` when a device is opened.

The preset `cross-windows` builds the same on Linux with [msvc-wine](https://github.com/mstorsjo/msvc-wine) in
`~/.local/opt/msvc` (or the directory the `MSVC_WINE` environment variable names) and runs the tests under Wine:

```sh
export WINEPREFIX=<a directory of its own>
cmake --workflow --preset cross-windows
```

Wine maps its COM names, from COM33 on, to the serial ports of this PC: a program that opens a COM name opens a real instrument.
No test does.

The browser tests run against that build through a script that runs `rfb.exe` under Wine, named in `RFBENCH_RFB`.
libFuzzer, the sanitizers and the benchmark are Linux only, and so are the tests of the serial port (on a
pseudo-terminal) and of the USB lists (on a made-up sysfs).

## Archives and releases

`cpack -C Release` in a build directory configured with `-DRFBENCH_TESTS=OFF` writes the archive to `package/` there
(`cmake/package.cmake`); `packaging/smoke.sh <unpacked archive>` tries it. An archive built on Linux runs from that system's glibc on.
`-DRFBENCH_SDR=<dir>` puts SoapySDR, its LimeSDR and PlutoSDR modules and their libraries into it; `packaging/build_sdr.sh <dir>` builds them,
on Windows in Git's bash with MSVC in the environment (`-DSoapySDR_DIR=<dir>/share/cmake/SoapySDR`, on Windows `<dir>/cmake`).
What goes into the archive brings its license into `licenses/`, and the source of an LGPL library into the `library-sources` archive.
A library under the GPL (librtlsdr, UHD) stays out: the whole archive would fall under it. `release.yml` adds the source of GCC's runtime.
`packaging/make_deb.sh <archive>` makes the Debian package of a Linux archive.

| Workflow | When | What |
| --- | --- | --- |
| `package.yml` | every push to `dev` and `main`, or by hand | the archives for Linux x86_64, Linux arm64 and Windows x64 and the Debian packages, each tried, as artifacts of the run |
| `release.yml` | by hand | CI, the archives, checksums and a GitHub release `v<VERSION.txt>`; a draft unless told otherwise |

Before a release set the version in `VERSION.txt` and `webui/package.json` (and its lock file), and write `packaging/release_notes.md`, the text of
the release. Run `release.yml` on `main`. A draft becomes the release, with its tag, when it is published on GitHub; then run `sync_version_tags.yml` for `vX` and `vX.Y`.

## Where tests live

Each component builds its own tests from its own directory: `sdk/transport/tests/`, `sdk/device/tests/`,
`plugins/<name>/tests/`, `measure/tests/`, `server/tests/`, `sdk/test_support/tests/`, `webui/src/lib/` (Vitest) and `webui/e2e/` (Playwright).
Test executables are named `rfbench_ut_<component>`, `rfbench_conformance_<plugin>` (label `conformance`) and `rfbench_hw_<plugin>` (the server's
layer 2 adds `rfbench_hw_measure`); the web UI's two CTest tests carry the labels `webui` and `webui_e2e`; hardware tests carry the label `hardware` (or `hw_long`); tests that need cabling carry `hardware_rf` and skip unless `RFBENCH_RF_SETUP` names it.

## Recorded sessions

A plugin opened with `?record=<file>` appended to its address writes every exchange with the device to a JSONL file. A unit
test replays it with `rfbench::transport::replay(file)` as the plugin's stream, so the plugin runs its real code against the
device's real answers without hardware. Recordings live in `plugins/<name>/tests/data/`. A recording may be edited to cut
repeated polls; the test then documents what was cut.

## Coverage

The preset `native-linux-coverage` (gcc, Debug, `--coverage -fprofile-update=atomic`) builds into `build/native-linux-coverage/`.
Build and run the offline tests with `cmake --build --preset native-linux-coverage-debug` and `ctest --preset native-linux-coverage -LE "hardware|hardware_rf|hw_long" -j8`,
then `gcovr -r . --object-directory build/native-linux-coverage --exclude 'build/.*' --exclude '\.cpm-cache/.*' --exclude '.*/tests/.*' --exclude '.*/fuzz/.*' --exclude 'webui/.*' --html-details build/coverage/index.html --print-summary`.
The test preset leaves out the frame-rate test of measure, whose limit an instrumented build misses.
The HTML report lands in `build/coverage/index.html`; the web UI is measured by `npx vitest run --coverage --coverage.include='src/**'` from `webui/` (every source file counts, not only the loaded ones); the report lands in `webui/coverage/` (git-ignored).

## Mutation testing

A run changes the code (a comparison, a boundary, an arithmetic operator, a removed call) and reports the changes no test
notices. It takes minutes, so it is run by hand when the tests of a covered file change, or before a release, not on each push.

C++ (`measure/src`, `sdk/device/src`, `sdk/transport/src`, `sdk/host/src`, `server/src`, `plugins/*/src`; `mull.yml`) uses [Mull](https://github.com/mull-project/mull/releases) for LLVM 21: the
packages `Mull-21-*` and `Mull-*` of one release, installed or unpacked (`dpkg-deb -x`) with `MULL` naming the `usr` directory.
All mutants are built into the binary once:

```sh
cmake --preset native-linux -B build/mull -DCMAKE_CXX_COMPILER=clang++-21 -DCMAKE_C_COMPILER=clang-21 -DRFBENCH_WEBUI=OFF \
  "-DCMAKE_CXX_FLAGS=-g -O0 -grecord-command-line -fpass-plugin=$MULL/lib/mull-ir-frontend-21"
cmake --build build/mull --config Debug --target rfbench_ut_measure rfbench_ut_codec
GTEST_FAIL_FAST=1 GTEST_FILTER='-*IsTimed*:*FrameRate*' $MULL/bin/mull-runner --timeout 30000 --workers 6 build/mull/Debug/rfbench_ut_measure
$MULL/bin/mull-runner --workers 6 build/mull/Debug/rfbench_ut_codec
```

A mutant is switched on by its identifier as an environment variable (`strings` lists them: `cxx_...:<file>:<line>:<column>:...`).
The server's suite takes minutes, so its mutants are run that way, each against the tests of its file.

The filter leaves out the timing tests, which the unoptimised build misses. A removed call reported on a line that builds a
temporary (`x.push_back(T{...})`) is usually the temporary's destructor, which no test can notice.

The web UI (`webui/stryker.config.json`: `src/lib`, without the `.svelte.ts` files, which Stryker cannot instrument, and the
list of coverage exceptions) uses StrykerJS, which `package.json` does not
list; `npm ci` removes it again:

```sh
cd webui && npm install --no-save @stryker-mutator/core@10.2.0 @stryker-mutator/vitest-runner@10.2.0 && npx stryker run
```

Code that only the browser runs (the canvas, `window`, downloads) reads as not covered.

## Benchmark

`bench/` measures the data path and is neither part of the default build nor a test:

```sh
cmake --build --preset native-linux-release --target rfbench_bench rfbench_plugin_sim
build/native-linux/Release/rfbench_bench --seconds 3
```

It runs three cases — IQ blocks and a large trace replayed by the bench's own device (a prepared block, so no signal
generator limits the rate), the sim's `iq` stream and the spectrum of IQ at 4096 points on one core — and prints MB/s, MS/s, frames/s, CPU time and C++ allocations per
frame for each stage: the `DeviceRunner` with a consumer in the process, the frame encoder and decoder, for the large trace the trace processing (`write` to `running`), `SendQueue`, and one and two
WebSocket clients, the second time with one of them reading slowly. The WebSocket lines count the CPU time and
allocations of the whole process, the clients included. `dropped` counts the frames missing by `sequence`.

| Option | Says | Default |
| --- | --- | --- |
| `--seconds <s>` | the length of each measurement | 3 |
| `--mode latest\|all` | the clients' delivery mode | `latest` |
| `--block <n>` | complex samples per IQ block | 16384 |
| `--points <n>` | points of each of the large trace's two channels | 100000 |
| `--host on` | run each case's device in a plugin host | off |
| `--rate <values/s>` | pace the replay device, per channel; 0: as fast as possible | 0 |
| `--device <address>` `--stream <id>` | one case on any device, e.g. `soapy:driver=lime`, instead of the three | — |
| `--write <id>=<value>` | a setting of that device, repeatable | — |
| `--plugins <dir>` | the plugin modules of `--device` | the build's `plugins/` |

## Fuzzing

The preset `native-linux-fuzz` (clang 21, Debug, AddressSanitizer and UndefinedBehaviorSanitizer) builds the libFuzzer
targets: `cmake --preset native-linux-fuzz && cmake --build --preset native-linux-fuzz-debug`. Each target is
`<dir>/fuzz/fuzz_<name>.cpp`, built as `build/native-linux-fuzz/Debug/rfbench_fuzzer_<name>`. One target runs for five
minutes (parsers) or fifteen (protocol and state machines):
`build/native-linux-fuzz/Debug/rfbench_fuzzer_fsh_reply build/native-linux-fuzz/fuzzing/fsh_reply/corpus plugins/fsh/fuzz/corpus/fsh_reply -max_total_time=300 -workers=4 -jobs=4`.
The first directory receives the grown corpus (under `build/`, not in git); the second is the committed seed corpus.

Seeds are `<dir>/fuzz/corpus/<name>/`, small files minimised with `-merge=1`. Every finding is stored as
`<dir>/fuzz/regressions/<name>/<short-name>`. Every preset builds `rfbench_fuzz_replay_<name>`, which runs both
directories through the target without libFuzzer; the ctest label `fuzz_replay` runs them in `ctest --preset native-linux`.
The replay of a device target (`fuzz_<plugin>_state`) fails when none of its inputs brings the device to a frame: after a change of
what a plugin asks, or in which order, the seed `every_call` needs the replies in the new order. The byte `0x15` in the place of a
reply is a query the device does not answer.

A finding becomes a test: minimise it (`-minimize_crash=1 -exact_artifact_path=<file>`), store it in regressions, add a
gtest in the unit tests of the library that feeds exactly those bytes and asserts the documented result, check that it
fails on the unfixed code, then fix the function where the bug is. The protocol targets load only the sim module, from
`build/<config>/fuzz_plugins`, so a fuzzed `device.open` cannot reach an instrument.

The target `session` plays several clients against one device manager, so its findings may be races. Its inputs under
ThreadSanitizer: `cmake --build --preset native-linux-tsan-debug --target rfbench_fuzz_replay_session`, then the program with
a corpus directory of about a hundred files at a time; more take over 10 GB.
