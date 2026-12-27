# Conventions

## Code

- C++26 (builds with GCC 16 and newer), no compiler extensions. Errors as `std::expected<T, Error>`; exceptions only inside a component, never
  across a plugin boundary.
- Names: `snake_case` for functions, variables and files; `PascalCase` for types; `kConstants` are not used, constants are
  `snake_case` `constexpr`.
- Units in names when a value is not in SI base units: `timeout_ms`, `level_dbm`; frequencies are `double` Hz.
- Members carry no `_` suffix or prefix: `mutex`, not `mutex_`. Every name says what the thing is: `elapsed`, not `time`.
  When a member and an accessor would share a name, the accessor is the noun and the member says more
  (`sequence()` / `settings_sequence`), never a suffix. No clang-tidy option forbids a suffix — `MemberSuffix` and
  `PrivateMemberSuffix` require one and are left empty — so review keeps this rule.
- Checks are spelled out: `has_value()` on `std::optional` and `std::expected`, `== nullptr` / `!= nullptr` on smart and
  raw pointers; never `!x` or `if (x)` on them. An optional or expected is read with `.value()`, `.value_or(...)`, or
  `*x` / `x->` after a visible `has_value()` in the same function (`if (!x.has_value()) { return ...; }` first). In tests,
  `ASSERT_TRUE(x.has_value())` and then `x.value()`. clang-tidy does not catch a `!x`; review does.
- Loops: range-based `for`; `std::views::iota` when only an index is needed (`iota(0, point_count)`),
  `std::views::enumerate` when both are (`enumerate(points)`). Each project's private header holds
  `using std::views::enumerate;` and `using std::views::iota;` inside the project's namespace, so calls read
  `enumerate(points)`.
- One component per directory with its own `CMakeLists.txt` and tests; a component includes another only through the
  interfaces listed in [architecture](../architecture.md#components).
- The layout of a component is the monorepo one ([architecture §Project layout](../architecture.md#project-layout)):
  `src/`, `src/include/<ns>/` (public headers), `src/include_private/` (private headers: inline helpers, the
  using-declarations, internal types), `tests/` (recordings in `tests/data/`), and `cmake/` only when the project needs
  its own helpers. A package one component uses is declared in its `CMakeLists.txt`, one several use in
  `cmake/requirements.cmake`; the sim plugin is the example of the layout.
- A plugin is split by concern, not by size: one file per concern. The sim plugin (`plugins/sim/src/`) is the example:
  `schema.cpp` (the schema building), `values.cpp` (the parameter table, the Value conversions and the window plan of a
  write), `read_write.cpp` (read, write, run), `acquire.cpp` (the acquire loops and the frame building),
  `sim_device.cpp` (the constructor and the driver seam).

## Comments and documents

- Describe the current state only. No history ("was", "no longer", "now"), no comparisons with earlier designs.
- No comment by default. A comment gives a unit or range the name does not show, a behaviour of hardware, firmware or a
  driver, the reason of a decision that is not obvious, or a trap for the caller. One short plain line, two at most. No
  description of a file at its top and none of what the next lines do; unclear code gets a better name. It does not refer
  to doc/, a plan or a task.
- The API in the public headers (`include/rfbench/`) is documented with Doxygen, `@param` and `@return` included. Internal
  code has neither.
- Documentation of a function, class or member is a `/** */` block, never `///`.
- A text in the UI is a label or a few words. An example goes into the placeholder, not into a sentence.
- A document holds what a reader needs to use, build, extend or debug the current program: no dates, plans, history,
  commit hashes or paths outside the repository, and at most 1000 lines. A decision is written as the rule it set.
- One place per fact; other documents link to it. Facts are precise (names, numbers with units, file paths); a missing
  fact is written as an open question.

## Changes

- A change does what was asked and no more. A contradiction between documents and code is reported, not silently resolved.
- Before it is finished a change passes the presets `native-linux`, `-asan` and `-tsan`, the formatters and clang-tidy.

## Tests

- Every new behavior has a unit test that fails when it breaks: break it once, see the test fail, restore. Plugins test
  against recorded sessions.
- CI is slow and stalls: wait for a condition, up to 30 s, never for a time; bound a latency with `test_support::latency()`;
  never wait for one frame of a running stream, as newer frames replace it.
- Tests use the device's own resources, terminated inputs or a named setup, never signals from the air.
- Hardware tests follow [the bench rules](hardware_bench.md).
- A test name says what is expected: `ATinySaScanOfTwoMinutesReportsBusyUntilItsEnd`.

### The core and the web UI

Everything the core offers has a control in the web UI, and the UI offers nothing else. Two kinds of test hold this:

- **Golden files** in `webui/src/lib/fixtures/`, written by C++ tests and compared as parsed JSON: one schema per plugin
  and mode (the conformance suite, [plugin guide](../plugin_guide.md#fixture)) and `protocol.json` (`ut_server`: methods,
  events, `measure.set` keys, measurement result and frame header fields, the server's enumerations). After a deliberate
  change, rewrite them with `RFBENCH_UPDATE_GOLDEN=1 ctest --test-dir build/native-linux -C Debug -R 'ConformanceSchema|ProtocolGolden'`
  and commit them with the change.
- **`webui/src/lib/coverage.test.ts`** reads those files. Every method, event and field has an entry in
  `lib/protocol.ts` naming the file that takes it up; every parameter and action is drawn by a component
  (`renderedIn` of `lib/rendered.ts`, whose functions the components themselves use). What has no control stands in
  `lib/coverage_exceptions.ts` with its reason; an exception without a gap fails too.

## Contracts

- What a caller must hold is a `RFBENCH_PRE`, what a function promises a `RFBENCH_POST`, an invariant inside one a
  `RFBENCH_ASSERT` ([contract.hpp](../../sdk/transport/src/include/rfbench/transport/contract.hpp)): C++26 contracts with GCC;
  with clang and MSVC, which have none, only the assert of a Debug build.
- A Debug build ends at a broken contract. A Release build writes it to the standard error and goes on, because ending the
  server would leave a generator's output on.
- A contract is for a mistake in our code. What comes from outside (a request, a file, a device's reply) is checked and
  answered with an error; the runner drops and logs a frame or a report that breaks the device model, whoever wrote the plugin.
- A parameter a `RFBENCH_POST` names is `const` in every declaration; a virtual function takes no contract.
- A Release build also keeps the bounds checks of the standard library (`cmake/hardening.cmake`).

## Style checks

- clang-tidy: no warnings under the repository's `.clang-tidy` (what clangd shows in the editor). A `NOLINT(check-name)`
  only with a reason on the same line. Command: `run-clang-tidy -p build/tidy '<source-dir regex>'`
  ([building and testing](building_and_testing.md)).
- Test code relaxes only the checks that fight it, in the project's own `tests/.clang-tidy` (`InheritParentConfig: true`),
  each disabled check named with a one-line reason in that file's header; the sim plugin's file is the pattern the other
  projects copy.
- clang-format (21), cmake-format and cspell pass over the whole tree; the CI's lint jobs check them and clang-tidy. The
  commands: [building and testing](building_and_testing.md). A new word goes into `.cspell.yml`.
- A `NOLINT` whose reason makes its line longer than 150 columns goes on the line above as `NOLINTNEXTLINE`: clang-format
  would move it away from the code it stands for.

## Commits

- One commit per reviewed change, made by the reviewer: message `<area>: <what changes>` (`fsh`, `measure`, `webui`, `docs`, ...).
- No co-author or tool attribution lines.
