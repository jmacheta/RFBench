# attic

`attic/v1/` is the previous implementation of RFBench (git tag `v1-final`): a C plugin ABI with typed measurement classes,
an acquisition engine, a JSON-RPC server and a GUI. It is not built and nothing may depend on it.

Use it only as reference for device facts: commands, timings and quirks in `attic/v1/plugins/<driver>/`, recorded device
sessions in `attic/v1/tests/data/`, device documentation in `attic/v1/doc/functional/instruments.md`. A step that uses a
fact from here names it in its report. The directory is deleted once every device is ported.
