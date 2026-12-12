# AGENTS.md

Instructions for AI coding agents. This file is a table of contents; the documents hold the rules.

| Task | Read |
| --- | --- |
| Any task: what RFBench is and how it is built | [README.md](README.md), [doc/architecture.md](doc/architecture.md) |
| Implementing a step of the plan | [doc/plan.md](doc/plan.md), [doc/development/working_on_a_step.md](doc/development/working_on_a_step.md) |
| Device model, plugin interface, SDK | [doc/device_model.md](doc/device_model.md) |
| Writing or changing a device plugin | [doc/plugin_guide.md](doc/plugin_guide.md), `doc/plugins/<plugin>.md` ([template](doc/plugins/TEMPLATE.md)) |
| Analyzer functions a plugin should offer | [doc/analyzer_features.md](doc/analyzer_features.md) |
| Server and its protocol | [doc/protocol.md](doc/protocol.md), [doc/server.md](doc/server.md) |
| Web UI | [doc/webui.md](doc/webui.md) |
| Measurement layer (markers, trace processing) | [doc/measurement.md](doc/measurement.md) |
| Building and testing | [doc/development/building_and_testing.md](doc/development/building_and_testing.md) |
| Hardware tests, the instruments and their rules | [doc/development/hardware_bench.md](doc/development/hardware_bench.md) |
| Code, comments, tests, commits | [doc/development/conventions.md](doc/development/conventions.md) |

`attic/` holds the previous implementation as reference for device facts only; see [attic/README.md](attic/README.md).
