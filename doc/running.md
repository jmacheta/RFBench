# Running RFBench

## Install

The [releases](https://github.com/jmacheta/RFBench/releases) hold everything but Tektronix's library:

| File | Runs on |
| --- | --- |
| `rfbench-<version>-linux-x86_64.deb` | Ubuntu 22.04, Debian 12 and later |
| `rfbench-<version>-linux-arm64.deb` | Raspberry Pi 3, 4 and 5 with the 64-bit Raspberry Pi OS 12 or later; Ubuntu and Debian as above |
| `rfbench-<version>-linux-*.tar.gz` | any other Linux with glibc 2.35 or newer |
| `rfbench-<version>-windows-x64.zip` | 64-bit Windows 10 and 11 |

- **Ubuntu, Debian, Raspberry Pi OS:** `sudo apt install ./rfbench-*.deb`, then start RFBench from the menu or with `rfb`.
  `sudo apt remove rfbench` removes it.
- **Windows:** unpack the archive and start `rfb.exe`. Windows may warn about an unknown publisher: *More info*, *Run anyway*.
- **Other Linux:** unpack the archive anywhere, start `./rfb`, and allow [USB access](#usb-access-on-linux) once.

Without arguments `rfb` starts the server and opens the web UI in the browser. Closing the terminal window ends it.

## Start

```sh
rfb serve                      # the server only, no browser
rfb serve --open               # the server and the browser
rfb devices                    # list what is found
```

The web UI is at <http://127.0.0.1:8080>. A simulated spectrum analyzer, network analyzer and receiver are always listed,
so you can try it without an instrument. If something is missing, the first lines of `rfb serve` say which plugin did not
load and why.

| Option | What it does |
| --- | --- |
| `--port <n>` | listen on another port (default 8080) |
| `--bind <ip>` | the address to listen on (default 127.0.0.1); `0.0.0.0` for all |
| `--address <a>` | an instrument that cannot be discovered; may be given several times |
| `--no-announce` | do not answer the search of other RFBench servers |
| `--log-level <level>` | `trace`, `debug`, `info` (default), `warning`, `error` |
| `--log-file <path>` | append the log to a file |
| `--plugin-host <name>=on\|off` | run a plugin in its own process, or in the server |

## Network

A server listens to your own computer only. To use it from another computer, start it with `rfb serve --bind 0.0.0.0` and
open `http://<its address>:8080`.

**There is no password and no encryption.** Whoever reaches the port controls your instruments, so use this on a trusted
network only. Web pages of other sites cannot connect. On Windows, allow `rfb` in the firewall for private networks.

A server started with `--bind` also answers other RFBench servers on the local network, which then list its instruments as
their own. `--no-announce` keeps it unlisted, not protected. Where the search does not reach, set
`RFBENCH_REMOTES=host:port,...` on the other computer, or give `--address remote:<host>?inner=<address there>`.
`RFBENCH_DISCOVERY=off` turns the search off.

## USB access on Linux

The `.deb` does this by itself. With the archive:

```sh
sudo cp udev/60-rfbench.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger
sudo usermod -aG plugdev $USER   # only over SSH, as on a Raspberry Pi without a screen; log in again
```

Close LibreVNA-GUI, tinySA-App or any other program that holds the instrument first.

## What each system needs

| Instrument | Linux x86_64 | Raspberry Pi | Windows |
| --- | --- | --- | --- |
| tinySA, LibreCAL, NanoVNA, LiteVNA | nothing | nothing | nothing |
| LibreVNA, LimeSDR, LibreSDR or PlutoSDR over USB | nothing | nothing | a driver, below |
| Instruments on the network | nothing | nothing | nothing |
| RTL-SDR, HackRF, Airspy, bladeRF, USRP | SoapySDR modules, below | the same | the same |
| Tektronix RSA | Tektronix's RSA API | not possible | Tektronix's RSA API |

An instrument that does not run on one computer can still be used from another: start RFBench on both, with `--bind` on the
one with the instrument.

### Drivers on Windows

| Instrument | Driver |
| --- | --- |
| LibreVNA | WinUSB; if Windows did not assign it, choose it for the device "LibreVNA" in [Zadig](https://zadig.akeo.ie) |
| LimeSDR-USB | WinUSB, chosen in Zadig; Lime's own driver does not work with RFBench, and LimeSuite's programs need it back |
| LimeSDR Mini | [the D3XX driver](https://ftdichip.com/drivers/d3xx-drivers/) |
| LibreSDR, PlutoSDR | [Analog Devices' driver](https://github.com/analogdevicesinc/plutosdr-m2k-drivers-win/releases) |

### SoapySDR modules for other SDRs

The releases bring the modules for the LimeSDR and the PlutoSDR only. For the others, on Debian, Ubuntu and Raspberry Pi OS:

```sh
sudo apt install soapysdr-module-rtlsdr     # or -hackrf, -airspy, -airspyhf, -bladerf, -uhd
```

The package brings the USB rules. A USRP also needs its images: `sudo uhd_images_downloader`. Modules in another directory
are found through `SOAPY_SDR_PLUGIN_PATH`; they must be built for SoapySDR 0.8. On Windows this was not tried.

### Tektronix's RSA API

Tektronix does not allow its library to be passed on, so download it from tek.com:

| System | Version | Download |
| --- | --- | --- |
| Linux x86_64 | 1.0.0014; 2.0.0096 streams wrongly and is refused | [RSA API for 64-bit Linux](https://www.tek.com/en/support/software/application/rsa-application-programming-interface--api-for-64bit-linux--v100014) |
| Windows x64 | 3.23.0022 or 5.6.0295 | [RSA API for 64-bit Windows](https://www.tek.com/en/support/software/application/rsa-application-programming-interface-api-for-64bit-windows-v560295) |

On Linux, unpack it and follow its `README_Install.txt`. On Windows, run the installer. RFBench looks in the system's
library path and in `/usr/local/lib` or `C:\Tektronix\RSA_API\lib\x64`. Without the library the analyzer is listed, and
opening it says that the library is missing.

## Files RFBench keeps

Recordings, calibrations and calibration kits are in `~/.local/share/rfbench/` (`$XDG_DATA_HOME/rfbench/`), on Windows in
`%LOCALAPPDATA%\rfbench\`.

## Licenses

RFBench is under the Boost Software License 1.0 (`LICENSE.txt`). The archives also hold libraries under their own licenses,
among them libusb, libiio, libad9361, SoapyPlutoSDR and Avahi under the LGPL 2.1: `licenses/` has the texts,
`licenses/SOURCES.txt` says where the sources are.
