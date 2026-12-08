# AGENTS.md

Instructions for AI coding agents. Read [README.md](README.md) and [doc/vision.md](doc/vision.md) first, then the
document for your task.

| Task | Read |
| --- | --- |
| What the product does | [doc/functional/](doc/README.md#functional-specification) |
| The plan you are implementing | [doc/development/mvp_plan.md](doc/development/mvp_plan.md) |
| Changing the code | [doc/development/architecture.md](doc/development/architecture.md) |
| Building and testing | [doc/development/building_and_testing.md](doc/development/building_and_testing.md) |
| Before committing: checks, comments, documents | [doc/development/style_and_checks.md](doc/development/style_and_checks.md) |
| What comes next, open decisions | [doc/roadmap.md](doc/roadmap.md) |

The JSON-RPC server, the web GUI and the `rfb serve` and `rfb token` commands are frozen: they build only with
`RFBENCH_SERVER=ON` and take no changes; they do not follow the ABI work and do not compile until they are ported back as
the web API.
