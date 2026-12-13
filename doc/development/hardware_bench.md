# Hardware bench and hardware test rules

The instruments are connected to the development machine. Hardware tests may use them freely within the rules below.

## Instruments and connections

| Instrument | Connection | Address / identity | Notes |
| --- | --- | --- | --- |
| tinySA ULTRA+ ZS407, fw `tinySA4_v1.4-347-gb87432b` | USB serial | USB `1781:0a44`, product `tinySA4`, tty found in sysfs | an **antenna** is on its RF port |
| R&S FSH20 (options K40, K42, K43, K15, K16) | LAN (VPN) | `192.168.11.117`, SCPI on TCP port 5555 | port 2 → attenuator → port 1; over USB it is a network device (RNDIS) at `172.16.10.10`, so LAN covers both |
| Tektronix RSA507A (tracking generator) | USB (vendor library `libRSA_API.so`) | USB `0699:a500` | tracking generator → 30 dB attenuator → RF input |
| LibreVNA | USB, through LibreVNA-GUI's SCPI server (`~/.local/bin/LibreVNA-GUI`) | | port 1 → 3 dB attenuator → LibreSDR RX1A; port 2 has an antenna and may transmit; on the USB bus (`1209:4121`) as of 2026-12-12 |
| LimeSDR-USB (LimeSuite 23.11, SoapySDR 0.8.1) | USB 3.0 (SoapySDR `driver=lime`) | USB `1d50:6108`, serial `0009070602503135` | **attached, receive only**; an FM antenna on `LNAW` (owner, 2026-12-11). Nothing transmits; the plugin never sets up TX |
| LibreSDR (AD9363, Pluto-compatible firmware) | USB (libiio, SoapySDR `driver=plutosdr`) and Ethernet through a USB adapter (RTL8153, host side `192.168.1.20/24`) | USB `0456:b673`, shows as ADALM-PLUTO; Ethernet `libre.local` (192.168.1.10). The soapy plugin opens it as `soapy:driver=plutosdr,uri=usb:…` or `…,uri=ip:…` ([soapy.md §6a](../plugins/soapy.md)) | attached (2026-12-11); RX1A gets the LibreVNA's port 1 through 3 dB; TX1/TX2 end in attenuators with nothing behind them (owner, 2026-12-11: LO leakage there is harmless). It transmits only under rule 2 |

Serial ports change names between boots. Identify a port only by its USB identity in
`/sys/class/tty/ttyACM*/device/../{idVendor,idProduct,product}`. Ports that must **never be opened**: the LibreCAL
(product `LibreCAL`), the PlutoSDR console (product `PlutoSDR (ADALM-PLUTO)`), and an ST-Link when one is plugged in.

## Rules for every hardware test

1. **Inputs**: no receiver input gets more than −10 dBm.
2. **No emission over the air**: the tinySA generator stays off (its port has an antenna); an SDR transmits only under a
   setup name of `RFBENCH_RF_SETUP` that says a cable and attenuator are fitted (plan P5h2 replaced `RFBENCH_RF_LOOPBACK`;
   no test transmits today, the SDR plugins never set up TX).
3. **Generators** used in a test stay at or below −20 dBm. FSH20 tracking generator: port 2 → 10 dB attenuator → port 1,
   at most 0 dBm allowed, tests use ≤ −20 dBm. RSA507A tracking generator: through 30 dB into its own input, at most
   0 dBm allowed, tests use ≤ −20 dBm. LibreVNA port 1: ≤ −30 dBm into the LibreSDR (agent rule for the tests; the plugin limits nothing).
4. **Outputs off at the end** of every test, also when it fails (a fixture's teardown, not the test body).
5. **Time limit**: every hardware test has a CTest `TIMEOUT`; long ones carry the label `hw_long`.
6. **RSA507A**: the GNSS antenna power stays off.
7. **Processes** started by a test are stopped by PID, never by a name pattern.
8. **Queries** (a documented command that only reads, `…?`) are allowed on every SCPI instrument (owner, 2026-12-11);
   the never-send lists of the plugin documents name the commands that change state.

These rules belong to the bench, not to the product: RFBench itself applies no limits.

## Running

Both tiers skip unless `RFBENCH_HARDWARE=1` (plan P5h2). A test whose instrument is not found (tinySA, RSA and LibreSDR
by discovery, LibreVNA by discovery and the GUI, FSH by `RFBENCH_FSH_HOST` not answering `*IDN?` within 5 s) skips with a
message naming the instrument.

- **Basic** tests carry the CTest label `hardware` (and `hw_long` where they are long). The device only needs to be
  attached: they check discovery, open, read, write and read-back, frames with the right shape, close and re-open, and
  timing. They assert nothing about what the RF input sees (no peak, no level, no noise-floor value) and switch no output
  on.
- **Advanced** tests carry the label `hardware_rf` (and `hw_long` where they are long). They measure over a known RF path
  and run only when `RFBENCH_RF_SETUP` — a comma-separated list of setup names — names the setup they need; otherwise
  they skip with a message naming it.

```
RFBENCH_HARDWARE=1 ctest --preset native-linux -L '^hardware$' --output-on-failure    # basic tier
RFBENCH_HARDWARE=1 RFBENCH_RF_SETUP=tinysa_antenna,librevna_thru \
  ctest --preset native-linux -L hardware_rf --output-on-failure                      # advanced tier
```

CTest matches `-L` as an unanchored regular expression, so plain `-L hardware` also lists the `hardware_rf` tests — they
skip unless their setup is named, but `'^hardware$'` is the basic tier alone.

## Setup names

`RFBENCH_RF_SETUP` names the cabling an advanced test measures over; every cabling condition is a setup name (plan P5h2
replaced `RFBENCH_TINYSA_ANTENNA`, `RFBENCH_RSA_LOOPBACK_DB` and `RFBENCH_RF_LOOPBACK`). Each name says which devices
and cables it means:

| Setup name | Cabling | Tests that need it |
| --- | --- | --- |
| `tinysa_antenna` | an antenna on the tinySA's RF port | `ATinySaSweepsTheFmBand` |
| `fsh_input_10db` | FSH port 2 through a 10 dB attenuator into port 1, tracking generator off | `AFshSweepsOnceSeesTheNoiseFloor` |
| `rsa_loopback_<dB>db` (dB ≥ 20) | the RSA tracking generator through a <dB> dB attenuator into the RSA's own RF input | `ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor`, `ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel` (the peak at the generator level minus the attenuation), `ARsaRunsInARunnerForSixtySeconds`, `ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack` (the last two switch the generator on) |
| `librevna_thru` | a thru from the LibreVNA's port 1 to port 2 | `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` |
| `librevna_p1_libresdr` | LibreVNA port 1 through a 3 dB attenuator into the LibreSDR's RX1A | `ALibreVnaDrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose` (switches the generator on at −30 dBm), `APlutoSdrTracesAWindowWiderThanOneCapture` (the VNA's output stays off: RX1A sees a 50 Ω load) |
| `lime_fm_antenna` | an FM antenna on the LimeSDR's `LNAW` | `ALimeSdrTraceFrameAcrossTheFmBand`, `ALimeSdrTracesAWindowWiderThanOneCapture` |

On this bench the fitted cabling is the antennas on the tinySA and on the LibreVNA's port 2 and LibreVNA port 1 through
3 dB into the LibreSDR's RX1A (≤ −30 dBm on port 1), and the FM antenna on the LimeSDR's `LNAW`; the advanced runs name
the setups they test, e.g. `tinysa_antenna,librevna_thru`. There is no thru from port 1 to port 2 on this bench: the
`librevna_thru` setup names cabling that is not fitted, and `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` fails here
until a thru is fitted. The RSA is not attached, so its tests skip.

Addresses stay variables: `RFBENCH_FSH_HOST` (default none: the FSH tests skip; on this bench `192.168.11.117`). Devices
on USB are found by discovery.
