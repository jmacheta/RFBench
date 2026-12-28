RFBench controls your RF instruments from one browser tab: spectrum analyzers, network analyzers, SDRs and generators of different vendors, on
Linux, Raspberry Pi and Windows.

## Instruments

tinySA Basic and Ultra, LibreVNA, LibreCAL, LimeSDR, LibreSDR and PlutoSDR, Rohde & Schwarz FSH4 – FSH20, Tektronix RSA507A, and the instruments of
another RFBench on the network. A simulated spectrum analyzer and network analyzer are always there to try it.

## What it does

- Up to six traces per plot with hold, average, math and memories; waterfall and persistence; several plots and instruments side by side.
- Markers, channel power, ACLR, occupied bandwidth, harmonics, TOI, phase noise, spurious search, masks and limit lines.
- S-parameters with Smith chart, time domain and gating; SOLT and LibreCAL calibration, de-embedding.
- IQ views, AM/FM/PM demodulation, SigMF recording and playback; generators and tracking generators.
- Export to CSV, Touchstone and PNG, with the settings of the measurement.

## Download

| System | File |
| --- | --- |
| Ubuntu 22.04, Debian 12 and later | `rfbench-*-linux-x86_64.deb` |
| Raspberry Pi 3, 4, 5 with a 64-bit system | `rfbench-*-linux-arm64.deb` |
| other Linux with glibc 2.35 or newer | `rfbench-*-linux-*.tar.gz` |
| Windows 10 and 11, 64-bit | `rfbench-*-windows-x64.zip` |

The `library-sources` and `gcc-runtime-source` files hold the source of bundled LGPL and GPL libraries; nobody needs them to run RFBench.

Start `rfb`, and the web UI opens in the browser. The Tektronix RSA needs Tektronix's own library, and some instruments need a USB driver on Windows:
[what each instrument needs](https://github.com/jmacheta/RFBench/blob/main/doc/running.md).

## Good to know

- The server listens on your computer only. With `--bind` it is open to the network, without a password or encryption.
- The packages were tried on Debian 12 and on Windows without instruments on USB; reports from a Raspberry Pi and from Windows with instruments are welcome.
