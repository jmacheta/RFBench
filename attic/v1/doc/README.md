# RFBench documentation

Draft for discussion. Every document describes the intended product; [roadmap.md](roadmap.md) says what exists and
which decisions are open.

- [Vision](vision.md): the problem, who it is for, principles, deployment, scope.
- [Roadmap and open decisions](roadmap.md): phases, effort, risks, decisions to take.

## Functional specification

- [Instruments](functional/instruments.md): the instrument model, capabilities, settings, calibration state, supported
  device classes and drivers.
- [Measurements](functional/measurements.md): the measurement catalog and what each needs from the instrument.
- [Client API](functional/api.md): the messages of the engine's API.
- [Interfaces](functional/interfaces.md): GUI, API, CLI, data formats, safety.

## Development

- [MVP plan](development/mvp_plan.md): the acquisition layer, the component targets, the ABI revision 0, the migration
  steps. The current work.
- [Architecture](development/architecture.md): processes, the core, the C plugin interface, threads and performance.
- [Building and testing](development/building_and_testing.md): presets, tests.
- [Style and checks](development/style_and_checks.md): format, lint and spell checks, where documentation goes.
