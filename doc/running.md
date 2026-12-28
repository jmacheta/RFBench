# Running RFBench

The [releases](https://github.com/jmacheta/RFBench/releases) hold everything but Tektronix's library:

| File | Runs on |
| --- | --- |
| `rfbench-<version>-linux-x86_64.deb` | Ubuntu 22.04, Debian 12 and later |
| `rfbench-<version>-linux-arm64.deb` | Raspberry Pi 3, 4 and 5 with the 64-bit Raspberry Pi OS 12 or later; Ubuntu and Debian as above |
| `rfbench-<version>-linux-*.tar.gz` | any other Linux with glibc 2.35 or newer; unpack it anywhere |
| `rfbench-<version>-windows-x64.zip` | 64-bit Windows 10 and 11; unpack it anywhere |

**Ubuntu, Debian, Raspberry Pi OS:** `sudo apt install ./rfbench-*.deb`, then start RFBench from the menu or with `rfb`. `sudo apt remove rfbench`
removes it.

**Windows:** start `rfb.exe`. Windows may warn about an unknown publisher: *More info*, *Run anyway*.

**Other Linux:** start `./rfb` in the unpacked directory, and allow [USB access](#usb-access-on-linux) once.

The web UI opens in the browser; closing the terminal window ends RFBench. `rfb serve` starts it without a browser.

The address is <http://127.0.0.1:8080>. A simulated spectrum analyzer and network analyzer are always listed, so this works without an instrument.
To reach a Raspberry Pi from another computer, start it with `rfb serve --bind 0.0.0.0`. There is **no password and no
encryption**: do this on a trusted network only.

## What each instrument needs

🧪 marks instruments RFBench was not tried on yet; the plugin was written from their documentation.

| Instrument | Linux x86_64 | Raspberry Pi | Windows |
| --- | --- | --- | --- |
| tinySA, LibreCAL | nothing | nothing | nothing |
| 🧪 NanoVNA, LiteVNA | nothing | nothing | nothing |
| LibreVNA | nothing | nothing | [a driver](#drivers-on-windows) |
| LimeSDR | nothing | nothing | [a driver](#drivers-on-windows) |
| LibreSDR, PlutoSDR over USB | nothing | nothing | [a driver](#drivers-on-windows) |
| LibreSDR, PlutoSDR over the network | nothing | nothing | nothing |
| 🧪 RTL-SDR, HackRF, Airspy, bladeRF, USRP | [their packages](#other-sdrs) | the same | [their modules](#other-sdrs) |
| R&S FSH | [its address](#rs-fsh) | the same | the same |
| 🧪 R&S ESR, ESRP | [its address](#rs-esr-and-esrp) | the same | the same |
| 🧪 Siglent SSA3000X, SVA1000X | [its address](#siglent-ssa3000x-and-sva1000x) | the same | the same |
| Tektronix RSA | [Tektronix's RSA API](#tektronix-rsa) | not possible: the library exists for x86_64 only | [Tektronix's RSA API](#tektronix-rsa) |

An instrument on a computer it does not run on can still be used from another one: start RFBench on both, with `--bind`
on the first, and its instruments are listed on the second.

`rfb devices` lists what is found. If something is missing, the first lines of `rfb serve` say which plugin did not load and why.

### USB access on Linux

The `.deb` does this by itself. With the archive:

```sh
sudo cp udev/60-rfbench.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger
sudo usermod -aG plugdev $USER   # only over SSH, as on a Raspberry Pi without a screen; log in again
```

Close LibreVNA-GUI, tinySA-App or any other program that holds the instrument first.

### Drivers on Windows

| Instrument | Driver |
| --- | --- |
| LibreVNA | WinUSB; if Windows has not assigned it by itself, choose it for the device "LibreVNA" in [Zadig](https://zadig.akeo.ie) |
| LimeSDR-USB | WinUSB, chosen for it in Zadig; Lime Microsystems' own driver does not work with RFBench, and LimeSuite's programs need it back |
| LimeSDR Mini | [the D3XX driver](https://ftdichip.com/drivers/d3xx-drivers/) |
| LibreSDR, PlutoSDR | [Analog Devices' driver](https://github.com/analogdevicesinc/plutosdr-m2k-drivers-win/releases) |

### Other SDRs

RFBench talks to them through SoapySDR modules, which it does not bring. On Debian, Ubuntu and Raspberry Pi OS install the one of yours,
with it come the USB rules:

```sh
sudo apt install soapysdr-module-rtlsdr     # or -hackrf, -airspy, -airspyhf, -bladerf, -uhd
```

A USRP also needs its images: `sudo uhd_images_downloader`. Modules in another directory, and those for Windows, are found through the
environment variable `SOAPY_SDR_PLUGIN_PATH`. They must be built for SoapySDR 0.8; on Windows this was not tried.

### LibreSDR and PlutoSDR over the network

A radio that is not found by itself is named: `rfb serve --address soapy:driver=plutosdr,uri=ip:192.168.1.10`.

### R&S FSH

No driver. The instrument needs the remote control option (K40).

```sh
rfb serve --address fsh:192.168.1.50    # over LAN: the address set in the instrument
```

Over USB the FSH is a network adapter with the address `172.16.10.10` and is found by itself.

### R&S ESR and ESRP

No driver. The plugin was written from the manual and not yet tried on an instrument: reports are welcome.

```sh
rfb serve --address esr:192.168.1.60    # the address set in the instrument
```

### Siglent SSA3000X and SVA1000X

```sh
rfb serve --address siglent:192.168.1.70    # System > Interface > LAN on the instrument
```

### Tektronix RSA

Tektronix does not allow its library to be passed on, so download it from tek.com:

| System | Version | Download |
| --- | --- | --- |
| Linux x86_64 | 1.0.0014; 2.0.0096 streams incorrectly and is refused | [RSA API for 64-bit Linux](https://www.tek.com/en/support/software/application/rsa-application-programming-interface--api-for-64bit-linux--v100014) |
| Windows x64 | 3.23.0022 or 5.6.0295 | [RSA API for 64-bit Windows](https://www.tek.com/en/support/software/application/rsa-application-programming-interface-api-for-64bit-windows-v560295) |

On Linux, unpack it and follow its `README_Install.txt` (library, USB rule and `/etc/cyusb.conf`). On Windows, run the installer.
RFBench looks in the system's library path and in `/usr/local/lib` or `C:\Tektronix\RSA_API\lib\x64`. Without the library the analyzer is
listed, and opening it says that the library is missing. Use a USB 3.0 port.

## Licenses

RFBench is under the Boost Software License 1.0 (`LICENSE.txt`). The archives also hold libraries under their own licenses, among them libusb,
libiio, libad9361, SoapyPlutoSDR and Avahi under the LGPL 2.1: `licenses/` has the texts, `licenses/SOURCES.txt` says where the sources are.
