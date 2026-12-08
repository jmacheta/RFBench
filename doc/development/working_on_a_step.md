# Working on a step

Instructions for the agent that implements a step of [the plan](../plan.md). The task file names the step; this document
says how to work.

## Before writing code

1. Read [architecture](../architecture.md), the documents the step names, and the code of the component's dependencies
   (their public headers only).
2. Read the step's scope and verification in the plan. The scope is the whole job: do not add features of later steps.
3. If the documents contradict each other or leave a decision open that the step needs, stop and report the question
   instead of choosing.

## While working

- Change files only inside the step's component directory, its document, `plugins/CMakeLists.txt` or the root
  `CMakeLists.txt` when the step adds a component. Changes elsewhere need a reason in the report.
- Never read or copy code from `attic/` into the build. Device facts from `attic/` may be used; say in the report which.
- Build and run the component's tests after every meaningful change: `cmake --build --preset native-linux-debug`, then
  `ctest --preset native-linux -R <suite>`.
- Write the tests the verification lists before calling the step done. A test must fail when the behavior it checks is
  removed; check this once per important test by breaking the code temporarily, and restore it.
- Hardware: follow [the bench rules](hardware_bench.md) exactly. Every hardware test has a time limit and switches outputs
  off in teardown.
- Do not run clang-format, cmake-format, cspell or clang-tidy ([conventions](conventions.md)).
- Do not commit; the reviewer commits after review.

## Finishing

Run the full verification of the step on all three presets:

```
cmake --workflow --preset native-linux
cmake --workflow --preset native-linux-asan
cmake --workflow --preset native-linux-tsan
```

Then write the report:

1. What was built, file by file.
2. Verification: each item of the step's verification list with its result (test names, counts, hardware results with
   measured values).
3. Deviations from the documents and why.
4. Open questions and known gaps.
5. The last line: `TASK-DONE`.
