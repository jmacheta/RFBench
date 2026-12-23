# Conventions

## Code

- C++26 (builds with GCC 15 and newer), no compiler extensions. Errors as `std::expected<T, Error>`; exceptions only inside a component, never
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
- A function that is not trivial has a Doxygen comment: what it does, `@param`, `@return`.

## Comments and documents

- Describe the current state only. No history ("was", "no longer", "now"), no comparisons with earlier designs.
- A comment is at most two sentences and says why, not what. It explains the code in place: it does not refer to a file
  in doc/, to a plan step id or to a working convention (a document's section number, a measurement row id like M37).
- A document describes the current state only: no plan step ids, no commit hashes, no decision dates or authors, no
  history, no paths outside the repository. A decision is written as the rule it set, in the present tense.
  Cross-references between documents (links and section anchors inside doc/) stay.
- Documents state facts precisely: names, numbers with units, file paths. A missing fact is written as an open question.

## Tests

- Every behavior a step adds has a unit test that fails without it. Plugins test against recorded sessions.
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

## Style checks

- clang-tidy: no warnings under the repository's `.clang-tidy` (what clangd shows in the editor). A `NOLINT(check-name)`
  only with a reason on the same line. Command: `run-clang-tidy -p build/native-linux '<source-dir regex>'`
  ([building and testing](building_and_testing.md)).
- Test code relaxes only the checks that fight it, in the project's own `tests/.clang-tidy` (`InheritParentConfig: true`),
  each disabled check named with a one-line reason in that file's header; the sim plugin's file is the pattern the other
  projects copy.
- clang-format (21), cmake-format and cspell pass over the whole tree; the CI's lint jobs check them and clang-tidy. The
  commands: [building and testing](building_and_testing.md). A new word goes into `.cspell.yml`.
- A `NOLINT` whose reason makes its line longer than 150 columns goes on the line above as `NOLINTNEXTLINE`: clang-format
  would move it away from the code it stands for.

## Commits

- One commit per verified step, made by the reviewer: message `<area>: <what changes>` (`fsh`, `measure`, `webui`, `docs`,
  `plan`, ...).
- No co-author or tool attribution lines.
