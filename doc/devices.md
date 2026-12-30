# Devices

`rfb devices` and the Devices page list what is found, each with its address. An instrument that cannot be found is added
with `rfb serve --address <address>` or typed into the address field of the Devices page. Opening a device leaves its
settings as they are and never switches an output on.

| Device | Tried on the instrument | Connection | What you get |
| --- | --- | --- | --- |
| [tinySA Basic, Ultra](#tinysa) | Ultra+ ZS407 | USB | spectrum, zero span, generator |
| [LibreVNA](#librevna) | yes | USB | network analyzer, spectrum analyzer, generator |
| [LibreCAL](#librecal) | yes | USB | calibration of a VNA without changing standards |
| [LimeSDR](#sdrs) | LimeSDR-USB | USB | spectrum, IQ, transmitter, tracking generator |
| [LibreSDR, PlutoSDR](#sdrs) | LibreSDR | USB, network | spectrum, IQ, transmitter, tracking generator |
| [R&S FSH4, 8, 13, 20](#rs-fsh) | FSH20 | LAN, USB | spectrum and network analyzer, tracking generator |
| [Tektronix RSA507A](#tektronix-rsa) | yes | USB | real-time spectrum with DPX, IQ, tracking generator |
| [Siglent SSA3000X, SVA1000X](#siglent) | no | LAN | spectrum analyzer, tracking generator; SVA: network analyzer |
| [R&S ESR, ESRP](#rs-esr-and-esrp) | no | LAN | EMI receiver and spectrum analyzer |
| [NanoVNA, LiteVNA](#nanovna-and-litevna) | no | USB | network analyzer (S11, S21) |
| [RTL-SDR, HackRF, Airspy](#sdrs) | no | USB | spectrum, IQ |
| [bladeRF, USRP](#sdrs) | no | USB, network | spectrum, IQ, transmitter |
| [Another RFBench](#another-rfbench) | yes | network | its instruments, as if they were here |
| [IQ recordings](#iq-recordings) | | | playback |
| `sim:analyzer`, `sim:vna`, `sim:receiver` | | | simulated instruments |

"No" means the support was written from the maker's documents and tested against a simulation only.
[Reports are welcome](https://github.com/jmacheta/RFBench/issues). What a system needs (drivers, libraries) is under
[Running](running.md#what-each-system-needs).

## tinySA

Address `tinysa:<port>`, for example `tinysa:/dev/ttyACM0` or `tinysa:COM5`; found by itself over USB.

- During a slow sweep (narrow RBW, wide span) the tinySA answers nothing else. A change waits for the sweep to end.
- It reports no overload. Watch the level against the maximum input shown.
- The Ultra draws small spurs of its own. Raise the attenuation by 10 dB: a spur rises by 10 dB, a real signal stays.
- Mode, automatic RBW and attenuation, preamp and spur removal show no value until you set them: the device does not tell.
- A generator output stays on when you close the device.
- The high input of the Basic and presets on the SD card are not offered.

## LibreVNA

Address `librevna:<serial>`; found by itself. Needs firmware 1.6.x. Close LibreVNA-GUI first: only one program can hold it.

- Its data is raw. [Calibrate](calibration.md) in RFBench.
- The ports take +10 dBm at most and have no protection.
- Spectrum sweeps are slow with *Signal ID* on (the default), because it removes images. Turn it off to see the sweep
  quickly; the noise floor then reads about 9 dB higher.
- An output switched on in generator mode stays on when you close the device.

## LibreCAL

Address `librecal:<serial>`; found by itself. Needs firmware 0.2.1 or newer. It opens no plot: its card shows ports and
temperature, and the [calibration dialog](calibration.md#with-a-librecal) of a VNA uses it.

- Use one program at a time with it (LibreVNA-GUI also opens it).
- Its temperature is called stable no earlier than a minute after power-up.
- With a Siglent file on its drive the module starts as another USB device and is not found: hold the Function button
  while powering it.

## SDRs

Address `soapy:driver=<driver>`, with `serial=` or `uri=` where there is more than one:
`soapy:driver=lime`, `soapy:driver=plutosdr,uri=ip:192.168.1.10`, `soapy:driver=rtlsdr`. Drivers: `lime`, `plutosdr`,
`rtlsdr`, `hackrf`, `airspy`, `airspyhf`, `bladerf`, `uhd`.

- Levels are in dBFS, not dBm, until you [calibrate the level](calibration.md#level-calibration-of-a-receiver).
- The tuner leaks at its own frequency, so RFBench keeps it outside the window you ask for.
- A signal at the tuner frequency minus some offset shows weaker at the tuner frequency plus that offset, where it can look
  like a signal of its own. **Calibrate RX** on a LimeSDR lowers it.
- A window wider than the sample rate is swept in steps. IQ is only available without steps.
- A transmitter is off until you switch the generator output on, and goes off on any fault or when you close the device.
  It has no level in dBm.
- **LimeSDR:** use USB 3. There is no automatic DC correction, so a spike can stand at the center.
- **LibreSDR, PlutoSDR:** one such device per server. The second receiver and transmitter, fast AGC and RSSI exist over
  `ip:` only. While transmitting, the sample rate is held to 2.5 MS/s. Over USB about 6 MS/s arrives without gaps, over
  Ethernet about 20 MS/s.
- **RTL-SDR, HackRF, Airspy, bladeRF, USRP:** not tried. The HackRF is used to receive only.

## R&S FSH

Address `fsh:<host>[:<port>]`, port 5555. Over USB the FSH is a network adapter at `172.16.10.10` and is found by itself.
The instrument needs the remote control option (K40).

- The instrument keeps its settings and error messages between sessions; RFBench shows what it has.
- 75 Ω assumes the R&S RAZ pad in front.
- Modes other than spectrum and network analyzer (distance to fault, power meter) and the instrument's own measurements are
  not offered.

## Tektronix RSA

Address `rsa:<serial>`; found by itself. Needs [Tektronix's RSA API](running.md#tektronixs-rsa-api) and a USB 3 port.
Sweeps over spans of 1 GHz and more take 2 s or longer.

## Siglent

Address `siglent:<host>`, port 5025. Read the address on the instrument under System, Interface, LAN.

- On an SVA1000X the data carries the instrument's own calibration. Switch it off there before you calibrate in RFBench.
  While RFBench measures, traces 1 and 2 of the instrument show Smith charts.

## R&S ESR and ESRP

Address `esr:<host>`, port 5025. ESR3, ESR7, ESR26, ESRP3 and ESRP7; the ESCI and ESPI are not supported.
The instrument's `*IDN?` answer must be the factory one.

- Receiver mode: readings at one frequency, scans over ranges, peaks and final measurement. Limit lines are RFBench's, not
  the instrument's.
- The attenuation below 10 dB is opened by the key on the instrument only.

## NanoVNA and LiteVNA

Address `nanovna:<port>`. Add `?max_frequency=<Hz>` if RFBench guesses the upper frequency of a V2 or LiteVNA wrongly.
Port 1 transmits, so there is no S12 and S22.

- NanoVNA-H and H4: its stored calibration can be applied; RFBench never writes or erases one.
- NanoVNA V2 and LiteVNA: the data is raw; calibrate in RFBench. Their screen shows "USB mode" while RFBench measures.

## Another RFBench

Address `remote:<host>[:<port>]?inner=<address there>`, port 8080. Servers on the local network that were started with
`--bind` are found by themselves; see [Network](running.md#network). The connection has no password and no encryption.

## IQ recordings

Every recording made in RFBench, and every [SigMF](https://sigmf.org) file copied into its `recordings` folder, is listed
as a device `file:<name>`. It plays at its own speed, can be paused, sought and looped, and behaves like a receiver.
Samples may be `cf32_le`, `ci16_le`, `ci8` or `cu8`, up to 32 channels. A recording too short to fill a spectrum shows
none.
