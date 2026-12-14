# Building and testing

## Requirements

Linux x86_64, GCC 14 or newer (CI: 14, the bench machine: 16; code must build with 14), CMake ≥ 3.30, Ninja. The web UI needs Node.js ≥ 22. Dependencies are fetched by CPM into `.cpm-cache/`;
a package one project uses is declared in that project's `CMakeLists.txt`, one several use in `cmake/requirements.cmake` ([architecture §Project layout](../architecture.md#project-layout)).

## Commands

| Task | Command |
| --- | --- |
| configure, build and test (Debug) | `cmake --workflow --preset native-linux` |
| build only | `cmake --build --preset native-linux-debug` |
| unit tests | `ctest --preset native-linux -LE "hardware|hw_long" -j8` |
| one component's tests | `ctest --preset native-linux -R <TestSuite>` |
| sanitizers | `cmake --workflow --preset native-linux-asan`, `cmake --workflow --preset native-linux-tsan` |
| clang-tidy, one project | `run-clang-tidy -p build/native-linux '<source-dir regex>'`, e.g. `run-clang-tidy -p build/native-linux 'plugins/sim'` (no warnings are allowed: [conventions](conventions.md#style-checks)) |
| hardware tests | see [hardware bench](hardware_bench.md) |
| cppcheck (optional) | `cmake --build --preset native-linux-debug --target static_analysis`; the target exists when cppcheck is installed (`cmake/static_analysis.cmake`) |
| run the server with its log | `build/<preset>/<Config>/rfb serve --log-level debug` (doc/server.md#logging) |

Build trees are `build/<preset>/`. A step of the plan is verified on all three presets (`native-linux`, `-asan`, `-tsan`).

## Where tests live

Each component builds its own tests from its own directory: `sdk/transport/tests/`, `sdk/device/tests/`,
`plugins/<name>/tests/`, `server/tests/`, `webui/src/lib/` (Vitest) and `webui/e2e/` (Playwright). Test executables are named
`rfbench_ut_<component>` and
`rfbench_hw_<plugin>`; hardware tests carry the label `hardware` (or `hw_long`); tests that need cabling carry `hardware_rf` and skip unless `RFBENCH_RF_SETUP` names it.

## Recorded sessions

A plugin opened with `?record=<file>` appended to its address writes every exchange with the device to a JSONL file. A unit
test replays it with `rfbench::transport::replay(file)` as the plugin's stream, so the plugin runs its real code against the
device's real answers without hardware. Recordings live in `plugins/<name>/tests/data/`. A recording may be edited to cut
repeated polls; the test then documents what was cut.

## Coverage

The preset `native-linux-coverage` (gcc, Debug, `--coverage -fprofile-update=atomic`) builds into `build/native-linux-coverage/`.
Build and run the offline tests with `cmake --build --preset native-linux-coverage-debug` and `ctest --preset native-linux-coverage -LE "hardware|hardware_rf|hw_long" -j8`,
then `gcovr -r . --object-directory build/native-linux-coverage --exclude 'build/.*' --exclude '\.cpm-cache/.*' --exclude '.*/tests/.*' --exclude '.*/fuzz/.*' --exclude 'webui/.*' --html-details build/coverage/index.html --print-summary`.
The HTML report lands in `build/coverage/index.html`; the web UI is measured by `npx vitest run --coverage --coverage.all=true --coverage.include='src/**'` from `webui/` (every source file counts, not only the loaded ones); the report lands in `webui/coverage/` (git-ignored).
