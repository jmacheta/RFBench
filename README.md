<h1 align="center">RFBench</h1>

<p align="center">
  <b>Your whole RF bench in one browser tab.</b><br>
  Spectrum analyzers, network analyzers, SDRs and generators, from any vendor, on Linux and Windows.
</p>

<p align="center">
  <a href="https://github.com/jmacheta/RFBench/actions/workflows/ci.yml"><img src="https://github.com/jmacheta/RFBench/actions/workflows/ci.yml/badge.svg?branch=main" alt="CI"></a>
  <a href="LICENSE.txt"><img src="https://img.shields.io/github/license/jmacheta/RFBench" alt="License: BSL-1.0"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20%7C%20Windows-blue" alt="Linux and Windows">
  <a href="https://github.com/jmacheta/RFBench/stargazers"><img src="https://img.shields.io/github/stars/jmacheta/RFBench?style=flat" alt="Stars"></a>
</p>

<p align="center">
  <a href="#quick-start">Quick start</a> •
  <a href="#supported-devices">Devices</a> •
  <a href="#features">Features</a> •
  <a href="#documentation">Documentation</a>
</p>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="doc/images/analyzer-dark.png">
  <img src="doc/images/analyzer-light.png" alt="A spectrum with a marker, an adjacent channel measurement and a waterfall">
</picture>

## Why RFBench?

Every instrument comes with its own application. It knows one vendor's hardware, often runs on Windows only, and forgets
your marker habits the moment you reach for the next box. A bench with four instruments means four programs, four ways to
place a marker and four file formats.

RFBench is one program for all of them:

- **One way of working.** Markers, limit lines, channel power and exports behave the same on a pocket-size tinySA and on a Tektronix RSA.
- **No lowest common denominator.** Each device keeps its own functions: triggers, detectors, preamps, calibration, generators.
- **Linux is not an afterthought.** It is where RFBench is developed. Windows is built and tested on every change.
- **Nothing to install on the client.** The instrument stays in the lab; you open a page on your laptop.
- **Free, open source, no account, no cloud.**

## Quick start

Get RFBench for Linux, Raspberry Pi or Windows from the [releases](https://github.com/jmacheta/RFBench/releases): install the `.deb`, or unpack the
archive, and start `rfb`. The web UI opens in the browser. [What each instrument needs](doc/running.md).

Or build it:

```sh
git clone https://github.com/jmacheta/RFBench.git && cd RFBench
cmake --preset native-linux                    # Windows: native-windows
cmake --build --preset native-linux-release
./build/native-linux/Release/rfb serve
```

Open <http://127.0.0.1:8080>. Connected instruments are already on the list: click one, press Run, and there is your signal.

**No instrument at hand?** A simulated spectrum analyzer and a simulated network analyzer are always on the list. Play with those.

[What you need to build it →](doc/building.md)

## Supported devices

**✅ Tested with the instrument itself**

| Device | Tested with | Connection | What you get |
| --- | --- | --- | --- |
| [tinySA Basic / Ultra](doc/devices.md#tinysa) | Ultra+ ZS407 | USB | spectrum, zero span, generator with modulation, screenshots |
| [LibreVNA](doc/devices.md#librevna) | LibreVNA | USB | network analyzer, spectrum analyzer, generator |
| [LibreCAL](doc/devices.md#librecal) | LibreCAL | USB | electronic calibration of a VNA without swapping standards |
| [LimeSDR](doc/devices.md#sdrs) | LimeSDR-USB | USB | live spectrum, IQ, transmitter, tracking generator |
| [LibreSDR / PlutoSDR](doc/devices.md#sdrs) | LibreSDR | USB, network | live spectrum, IQ, transmitter, tracking generator |
| [Rohde & Schwarz FSH4 – FSH20](doc/devices.md#rs-fsh) | FSH20 | LAN, USB | spectrum and network analyzer, tracking generator |
| [Tektronix RSA507A](doc/devices.md#tektronix-rsa) | RSA507A | USB | real-time spectrum with DPX, IQ, tracking generator |
| [Another RFBench](doc/devices.md#another-rfbench) | | network | the instruments of a remote bench, as if they were local |

**🧪 Not tested yet**: written from the maker's documentation or source code and tested against a simulated instrument only. Expect
surprises, and please [tell us](https://github.com/jmacheta/RFBench/issues) whether yours works.

| Device | Connection | What you get |
| --- | --- | --- |
| [Siglent SSA3000X, SSA3000X Plus, SVA1000X](doc/devices.md#siglent) | LAN | spectrum analyzer, tracking generator; SVA1000X: network analyzer |
| [Rohde & Schwarz ESR, ESRP](doc/devices.md#rs-esr-and-esrp) | LAN | EMI receiver: scans, readings, peaks, final measurement; spectrum |
| [NanoVNA-H / H4, NanoVNA V2, LiteVNA](doc/devices.md#nanovna-and-litevna) | USB | network analyzer: S11 and S21 with any number of points |
| [RTL-SDR, HackRF, Airspy](doc/devices.md#sdrs) | USB | live spectrum, IQ |
| [bladeRF, USRP](doc/devices.md#sdrs) | USB, network | live spectrum, IQ, transmitter |

Yours is missing? [A plugin](doc/plugin_guide.md) describes the device; the user interface comes for free.

## Features

📈 **See the signal**: up to six traces per plot, max/min hold and averaging, waterfall, persistence, trace math and memories.
Tile as many plots and instruments side by side as your screen holds.

📍 **Measure it**: peak, delta, noise and N dB markers; channel power, ACLR, occupied bandwidth, C/N, harmonics, TOI, burst power,
phase noise, spurious search; emission masks, limit lines and ripple limits with a clear pass or fail. An SDR reads in dBm once
you calibrate it against a generator.

🎯 **Characterize networks**: Smith chart, magnitude, phase, group delay, VSWR, time domain with gating; SOLT and electronic
calibration, de-embedding, port extension.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="doc/images/vna-dark.png">
  <img src="doc/images/vna-light.png" alt="A band-pass filter as log magnitude, Smith chart, magnitude and phase, and VSWR">
</picture>

📻 **Work with IQ**: constellation and IQ over time, AM/FM/PM demodulation with modulation depth, deviation and SINAD; record to
[SigMF](https://sigmf.org) and play it back as if the radio were there.

🔧 **Generate**: carriers and modulation, tracking generator sweeps with one-press normalization.

💾 **Take it with you**: CSV, Touchstone and PNG, each with the settings it was measured with.

## Everyday commands

```sh
# rfb is ./build/native-linux/Release/rfb
rfb devices                                    # what is connected?
rfb serve --bind 0.0.0.0                       # share the bench: other RFBench servers on the network list its devices
rfb serve --address fsh:192.168.1.50           # add an instrument that cannot be discovered
rfb serve --port 9000                          # another port
```

A server listens to your own computer only. With `--bind` it is announced on the local network and has **no password and
no encryption**: whoever reaches it controls your instruments, so use it on a trusted network only (`--no-announce` keeps
it unlisted, not protected). Web pages of other sites cannot connect. On Windows, allow `rfb` in the firewall for private networks.

## Documentation

| I want to … | Read |
| --- | --- |
| run it, and know what my instrument needs | [Running RFBench](doc/running.md) |
| build it, on Linux or Windows | [Building from source](doc/building.md) |
| use the web page | [Using the web UI](doc/webui.md) |
| understand what a measurement does | [Measurements](doc/measurements.md) |
| calibrate | [Calibration](doc/calibration.md) |
| know what my instrument can do | [Devices](doc/devices.md) |
| control it from a script | [Network protocol](doc/protocol.md) |
| add my own instrument | [Writing a plugin](doc/plugin_guide.md) |

Found a bug or own an instrument RFBench should speak to? [Open an issue](https://github.com/jmacheta/RFBench/issues).

## License

[Boost Software License 1.0](LICENSE.txt): use it at work, at home, in your product.
The UI font is a subset of IBM Plex Sans under the [SIL Open Font License](webui/public/fonts/OFL.txt).
The downloads bring libraries under their own licenses, among them LGPL 2.1: see `licenses/` in the archive.

Product names belong to their owners. RFBench is an independent project, not made or endorsed by any instrument maker.
