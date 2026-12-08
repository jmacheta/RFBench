# Conventions

## Code

- C++26 (builds with GCC 14 and newer), no compiler extensions. Errors as `std::expected<T, Error>`; exceptions only inside a component, never
  across a plugin boundary.
- Names: `snake_case` for functions, variables and files; `PascalCase` for types; `kConstants` are not used, constants are
  `snake_case` `constexpr`.
- Units in names when a value is not in SI base units: `timeout_ms`, `level_dbm`; frequencies are `double` Hz.
- One component per directory with its own `CMakeLists.txt` and tests; a component includes another only through the
  interfaces listed in [architecture](../architecture.md#components).
- A function that is not trivial has a Doxygen comment: what it does, `@param`, `@return`.

## Comments and documents

- Describe the current state only. No history ("was", "no longer", "now"), no comparisons with earlier designs.
- A comment is at most two sentences and says why, not what.
- Documents state facts precisely: names, numbers with units, file paths. A missing fact is written as an open question.

## Tests

- Every behavior a step adds has a unit test that fails without it. Plugins test against recorded sessions.
- Hardware tests follow [the bench rules](hardware_bench.md).
- A test name says what is expected: `ATinySaScanOfTwoMinutesReportsBusyUntilItsEnd`.

## Checks deferred to the final step

clang-format, cmake-format, cspell and clang-tidy run once, in the final step of [the plan](../plan.md). Steps before it do
not spend time on them; they keep code readable and consistent with the surrounding code.

## Commits

- One commit per verified step, made by the reviewer: message `P<n>: <what the step delivers>`, body with the verification
  results.
- No co-author or tool attribution lines.
