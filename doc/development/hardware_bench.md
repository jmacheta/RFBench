# Hardware bench and hardware test rules

The bench instruments are connected to the development machine; a test whose instrument is not found skips (Running).
Hardware tests may use them freely within the rules below.

## Instruments and connections

| Instrument | Connection | Address / identity | Notes |
| --- | --- | --- | --- |
| tinySA ULTRA+ ZS407, fw `tinySA4_v1.4-347-gb87432b` | USB serial | USB `1781:0a44`, product `tinySA4`, tty found in sysfs | an **antenna** is on its RF port |
| R&S FSH20 (options K40, K42, K43, K15, K16) | LAN (VPN) | `192.168.11.117`, SCPI on TCP port 5555 | port 2 → attenuator → port 1; over USB it is a network device (RNDIS) at `172.16.10.10`, so LAN covers both |
| Tektronix RSA507A (tracking generator) | USB (vendor library `libRSA_API.so`) | USB `0699:a500` | **not attached now**; when attached: tracking generator → 30 dB attenuator → RF input, and its advanced tests run with `rsa_loopback_30db` |
| LibreCAL | USB serial (the `librecal` plugin) | USB `1209:4122`, product `LibreCAL`, fw 0.3.0, 4 ports | LibreCAL port 1 and port 2 are cabled to the LibreVNA's port 1 and port 2. Tests send queries and switch standards only, and end with all ports `none` ([librecal.md](../plugins/librecal.md)) |
| LibreVNA | USB (`1209:4121`, the plugin speaks the device protocol with libusb, no GUI) | | cabled to the LibreCAL (port 1 → port 1, port 2 → port 2); the `librevna_thru` tests need port 1 → 3 dB attenuator → port 2 instead |
| LimeSDR-USB (LimeSuite 23.11, SoapySDR 0.8.1) | USB 3.0 (SoapySDR `driver=lime`) | USB `1d50:6108`, serial `0009070602503135` | **attached, receive only**; all RX inputs are terminated. Nothing transmits; the plugin never sets up TX |
| LibreSDR (AD9363, Pluto-compatible firmware) | USB (libiio, SoapySDR `driver=plutosdr`) and Ethernet through a USB adapter (RTL8153, host side `192.168.1.20/24`) | USB `0456:b673`, shows as ADALM-PLUTO; Ethernet `libre.local` (192.168.1.10). The soapy plugin opens it as `soapy:driver=plutosdr,uri=usb:…` or `…,uri=ip:…` ([soapy.md §6a](../plugins/soapy.md)) | attached; TX1A → 25 dB attenuator → RX1A (`libresdr_loopback_25db`), so `libresdr_antenna` does not hold now; the other TX ports end in attenuators with nothing behind them (LO leakage there is harmless). It transmits only under rule 2 |

Serial ports change names between boots. Identify a port only by its USB identity in
`/sys/class/tty/ttyACM*/device/../{idVendor,idProduct,product}`. The LibreCAL (product `LibreCAL`) is a
bench device like the others: its port is open to the calibration code, and only a test never overwrites the
coefficients stored in it. Ports that must **never be opened**: the PlutoSDR console (product `PlutoSDR (ADALM-PLUTO)`), and an ST-Link when one is plugged in.

## Rules for every hardware test

1. **Inputs**: no receiver input gets more than −10 dBm.
2. **No emission over the air**: the tinySA generator stays off (its port has an antenna); an SDR transmits only under a
   setup name of `RFBENCH_RF_SETUP` that says a cable and attenuator are fitted (no SDR test transmits, the SDR plugins
   never set up TX). The LibreVNA's generator and its port 2 sweep stimulus are allowed on the port 2 port; the level
   follows rule 3.
3. **Generators** used in a test stay at or below −20 dBm. FSH20 tracking generator: port 2 → 10 dB attenuator → port 1,
   at most 0 dBm allowed, tests use ≤ −20 dBm. RSA507A tracking generator: through 30 dB into its own input, at most
   0 dBm allowed, tests use ≤ −20 dBm. LibreVNA: port 1 into the LibreCAL, or through 3 dB into port 2, its stimulus, generator and tracking generator in tests at ≤ −20 dBm
   (an agent rule like the other generators; the plugin limits nothing).
4. **Outputs off at the end** of every test, also when it fails (a fixture's teardown, not the test body).
5. **Time limit**: every hardware test has a CTest `TIMEOUT`; long ones carry the label `hw_long`.
6. **RSA507A**: the GNSS antenna power stays off.
7. **Processes** started by a test are stopped by PID, never by a name pattern.
8. **Queries** (a documented command that only reads, `…?`) are allowed on every SCPI instrument;
   the never-send lists of the plugin documents name the commands that change state.
9. **The FSH's calibration is never run or written**: no calibration commands —
   `CALCulate:CALKit*` and `CALibration:*` or the like (K40 §7.3.8) — the queries `CAL:MODE?` and `CAL:STAT?` only read
   and are allowed (rule 8); `MMEM` file writes are forbidden likewise (fsh.md §2 "Never send").

These rules belong to the bench, not to the product: RFBench itself applies no limits.

## Running

Both tiers skip unless `RFBENCH_HARDWARE=1`. A test whose instrument is not found (tinySA, RSA, LibreSDR and
LibreVNA by discovery, FSH by `RFBENCH_FSH_HOST` not answering `*IDN?` within 5 s) skips with a message naming the
instrument.

- **Basic** tests carry the CTest label `hardware` (and `hw_long` where they are long). The device only needs to be
  attached: they check discovery, open, read, write and read-back, frames with the right shape, close and re-open, and
  timing. They assert nothing about what the RF input sees (no peak, no level, no noise-floor value); a sweep's own
  stimulus stays within rule 3 and no other output is switched on — except the LibreVNA generator test,
  which switches the generator on at −30 dBm and off again at its end. The LimeSDR's tests read its terminated inputs and
  the chip's internal digital test signal; nothing leaves the chip.
- **Advanced** tests carry the label `hardware_rf` (and `hw_long` where they are long). They measure over a known RF path
  and run only when `RFBENCH_RF_SETUP` — a comma-separated list of setup names — names the setup they need; otherwise
  they skip with a message naming it.

```
RFBENCH_HARDWARE=1 ctest --preset native-linux -L '^hardware$' --output-on-failure    # basic tier
RFBENCH_HARDWARE=1 RFBENCH_RF_SETUP=tinysa_antenna \
  ctest --preset native-linux -L hardware_rf --output-on-failure                      # advanced tier
```

CTest matches `-L` as an unanchored regular expression, so plain `-L hardware` also lists the `hardware_rf` tests — they
skip unless their setup is named, but `'^hardware$'` is the basic tier alone.

## Setup names

`RFBENCH_RF_SETUP` names the cabling an advanced test measures over; every cabling condition is a setup name. Each
name says which devices and cables it means:

| Setup name | Cabling | Tests that need it |
| --- | --- | --- |
| `tinysa_antenna` | an antenna on the tinySA's RF port | `ATinySaSweepsTheFmBand`, `ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak`, `ATinySaZeroSpanVideoTriggerFiresBelowAStationLevel` |
| `fsh_input_10db` | FSH port 2 (the tracking generator's output) through a 10 dB attenuator into port 1 | `AFshSweepsOnceSeesTheNoiseFloor` (the generator off), `AFshMeasuresTheThruOfTheTrackingGenerator` (the generator on at −20 dBm, rule 3) |
| `rsa_loopback_<dB>db` (dB ≥ 20) | the RSA tracking generator through a <dB> dB attenuator into the RSA's own RF input | `ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor`, `ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel` (the peak at the generator level minus the attenuation), `ARsaRunsInARunnerForSixtySeconds`, `ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack`, `ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached`, `ARsaUnitsTracesAndVbwMatchTheDevice`, `ARsaOverrangeShowsInTheStatus`, `ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent`, `ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel`, `ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc`, `ARsaMeasuresTheFrameRate` (all of these except the noise-floor test switch the generator on) |
| `librevna_thru` | the LibreVNA's port 1 through a 3 dB attenuator to port 2 | `ALibreVnaMeasuresTheThruOfPortOneToPortTwo`, `ALibreVnaPowerSweepOfTheThruStaysFlat`, `ALibreVnaSignalIdMovesTheImageLines`, `ALibreVnaThruDividedByItsStoredMemoryReadsZero` (the server's layer 2, `server/tests/hw_measure.cpp`) |
| `librevna_librecal` | the LibreVNA's port 1 on the LibreCAL's port 1 and port 2 on port 2 | `HwCalibration.TheCorrectedStandardsAgreeWithTheFactoryCoefficients` (the server's calibration at −20 dBm, `server/tests/hw_measure.cpp`; with `RFBENCH_CAL_FIXTURE=<path>` it also writes the calibration it made) |
| `libresdr_antenna` | an antenna on the LibreSDR's RX1A | `APlutoSdrTracesAWindowWiderThanOneCapture` |
| `libresdr_loopback_<dB>db` (dB ≥ 20) | the LibreSDR's TX1A through a <dB> dB attenuator into its own RX1A | none yet |

On this bench the fitted cabling is the antenna on the tinySA, the LibreSDR's TX1A through 25 dB into its RX1A, and the
LibreVNA's ports 1 and 2 on the LibreCAL's ports 1 and 2:
`RFBENCH_RF_SETUP=tinysa_antenna,libresdr_loopback_25db,librevna_librecal`; `librevna_thru` replaces `librevna_librecal` when the thru is fitted
instead of the LibreCAL. The FSH carries the thru on `fsh_input_10db`. An advanced test runs with its instrument's setup names added to the value — `rsa_loopback_30db` for the RSA's, `fsh_input_10db` for the FSH's.

Addresses stay variables: `RFBENCH_FSH_HOST` (default none: the FSH tests skip; on this bench `192.168.11.117`). Devices
on USB are found by discovery.
