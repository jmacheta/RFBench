# Vision

## The problem

A lab that owns an R&S FSV, a Tektronix RSA306, a Siglent SVA, a tinySA and a few SDRs runs five programs, each tied to
one vendor or one device, with five data formats and no common way to script them. Vendor applications (SignalVu-PC,
R&S InstrumentView and VSE, Keysight PathWave, Signal Hound Spike) are closed, mostly Windows-only and drive only their
own hardware. Open-source tools cover slices: SDR receivers (SDR++, SDRangel), single-device GUIs (QtTinySA,
LibreVNA-GUI), driver libraries without a GUI or a common model (PyMeasure, QCoDeS), raw SCPI consoles (lxi-tools) and
oscilloscope-centered clients (ngscopeclient). AI agents can drive a scope through one of many MCP servers, but none of
them knows what a resolution bandwidth or a channel power measurement is.

## What RFBench is

A vendor-neutral RF measurement application:

- one measurement model for swept spectrum analyzers, real-time spectrum analyzers, SDRs and VNAs, in which an SDR or a
  USB real-time analyzer becomes a spectrum analyzer through host-side signal processing;
- measurements (channel power, ACP, OBW, harmonics, spurious search, limit tests, S-parameters) that run on any
  instrument able to deliver the data they need, natively on the instrument when it offers them;
- results that carry everything needed to trust and repeat them: the settings the instrument actually applied, its
  identity, the calibration state of the values and overload flags;
- one API used by the GUI, Python scripts, the command line and AI agents, so that anything the GUI does can be
  automated;
- device support in plugins, loaded at run time or linked into the program;
- Linux, Windows and macOS.

## Who it is for

| User | Need |
| --- | --- |
| R&D and test engineers with a mixed instrument fleet | one tool and one data format; scripted measurements for regression tests |
| Production and CI of RF products | headless pass/fail tests with limit lines, reproducible records |
| EMC pre-compliance | scans with CISPR bands, detectors, antenna and cable factors on affordable hardware |
| Education and radio amateurs | tinySA, NanoVNA and SDRs used as real instruments, with calibration |
| AI agents and their operators | autonomous measurements with safe, semantic tools and summaries instead of raw SCPI |

## Principles

1. **Computation runs in the engine, by default on the user's machine.** The engine, its signal processing and the
   measurements run on the user's machine, or on a lab server in the headless topology. Only the connection to an
   instrument is remote: a relay next to the instrument forwards its transport, or hosts its driver when the vendor
   library has to run there ([remote instruments](functional/remote_instruments.md)).
2. **The GUI has no private API.** The GUI is a client of the same API as scripts and agents.
3. **Capabilities, not instrument classes.** An instrument offers capabilities (a swept spectrum, an IQ stream,
   S-parameters, a tracking generator); a device that is both a spectrum analyzer and a VNA offers both
   ([instruments](functional/instruments.md)).
4. **Requested is not applied.** Every setting reports the value the instrument applied, and every result reports the
   settings it was taken with.
5. **Honest units.** A value is calibrated by the instrument, calibrated by the user against a reference, or relative
   (dBFS); the result says which.
6. **Safe by default for automation.** Input power limits, generator output limits and command allow- and deny-lists
   are enforced by the engine, not by the client, according to the role of each client.
7. **Cheap drivers.** Most of the cost of the project is drivers. Instruments that share a SCPI dialect are described by
   data files, and drivers can also run outside the engine process.
8. **Zero configuration.** Instruments are discovered (LAN, USB), vendor libraries are found in their standard
   locations, and a simulated instrument is always available.

## Deployment

| Topology | Where things run | Typical use |
| --- | --- | --- |
| Single machine | engine, GUI and instruments (LAN or USB) on one PC | bench work |
| Relay | engine and GUI on the user's PC; a relay on a Raspberry Pi or mini-PC next to a remote instrument | instrument in another room, lab or chamber |
| Headless engine | engine on a lab server; GUIs, scripts and agents connect over the network | CI, long monitoring, agents, shared instruments |

The topologies combine: a headless engine can use relays.

## Scope

In scope: spectrum and IQ acquisition, the measurements in the [catalog](functional/measurements.md), VNA acquisition
and display, scalar network analysis with a tracking generator, calibration of SDR levels, limit tests, recording and
replay, automation and agent access.

Real-time spectrum analysis reaches the level of SignalVu step by step: the persistence spectrum in phase 2, the
frequency mask trigger in phase 3, and full-rate IQ only with the engine next to the instrument.

Out of scope:

- digital demodulation and standard-specific analysis (5G NR, LTE, WLAN EVM); plugins may add them later;
- certified EMC compliance testing: the EMC features are pre-compliance;
- an SDR receiver application (SDR++, SDRangel do that);
- oscilloscopes and protocol decoding (ngscopeclient does that).
