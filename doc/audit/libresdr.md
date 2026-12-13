# Audit Q7: LibreSDR / PlutoSDR-compatible AD9363 (SoapySDR `plutosdr`, libiio)

Sources: **SP** = SoapyPlutoSDR 0.2.2 source (`~/Dokumenty/strata/v2/soapyplutosdr-0.2.2/PlutoSDR_Settings.cpp`, `PlutoSDR_Streaming.cpp`: the module the plugin
loads); **AD** = Analog Devices AD9361 Linux driver documentation (https://wiki.analog.com/resources/tools-software/linux-drivers/iio-transceiver/ad9361,
moved to developer.analog.com; the page could not be fetched on 2026-12-13, so every attribute name taken from it is "unverified"); **SO** =
[doc/plugins/soapy.md](../plugins/soapy.md) (§6 plutosdr: schema from the device ranges, calibration, gaps); **SCH** = `plugins/soapy/src/schema.cpp`.
The plugin shares the schema of the LimeSDR ([limesdr.md](limesdr.md)); this file lists what differs. The module is thin: `getSettingInfo` and
`writeSetting` are empty (SP lines 301-318), so every device function beyond the Soapy calls needs libiio directly (the plugin would link libiio or write
through the module's context).

Reachable through the module today (SP): RX frequency 70 MHz-6 GHz, sample rate 65.1 kHz (with libad9361) to 61.44 MHz, RF bandwidth list 0.2-10 MHz,
gain 0-73 dB (element `PGA`), antenna `A_BALANCED`, gain mode (`setGainMode` AGC slow attack / manual, SP 399-403), sensors (`listSensors`: xadc temperature,
supply voltages, adm1177 current and power when present, SP 199-241). Plugin schema (SO §6b): the LimeSDR ids with the device's ranges; no gain mode, no sensors.

## Frequency, bandwidth, sample rate

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| RF frequency | `setFrequency` 70 MHz-6 GHz (SP; AD9363 range as reported by the module) | `sweep.*`, derived `rf.frequency` | none | - |
| Sample rate | `setSampleRate` (SP 647-663), FIR decimation via libad9361 | derived read-only | choose the rate | Q7f |
| RF bandwidth | discrete 0.2, 1, 2 .. 10 MHz list (SP `listBandwidths`) | read-only, follows the rate | user filter choice | Q7f |
| RX FIR filter (`filter_fir_config`, `rx_path_rates`) | AD (unverified) | none | decimation filters: set by libad9361 inside `setSampleRate` | - |
| Frequency correction (reference oscillator) | `xo_correction` attribute (AD, unverified); the module has no `setFrequencyCorrection` | none | correct a 40 MHz TCXO error: a stored calibration, owner decides | Q7f |

## Gain, AGC, receive path

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Manual gain | `hardwaregain` 0-73 dB (SP 419) | `gain`, `gain.pga` | none | - |
| AGC mode | `gain_control_mode` manual, slow_attack, fast_attack, hybrid (AD, unverified); module maps AGC to `slow_attack` (SP 399-403) | none | AGC on/off (module); fast attack and hybrid need libiio | Q7f |
| RSSI | `in_voltage0_rssi` (AD, unverified) | none | a calibrated-ish level readout from the chip: useful for a level check against FFT | Q7f |
| Antenna / port select | `rf_port_select` `A_BALANCED` only (SP 327-333); AD9363 has more inputs (unverified) | `antenna` | none through the module | - |
| Reference level, absolute calibration | none | dBFS plugin copy | as LimeSDR | Q7f |
| Second RX channel | AD9363 is 2RX2TX per AD datasheet (unverified); the module reports 1 channel (SP 117-120, SO §6b) | `channel` 0-0 | MIMO unreachable through this module | - |

## Tracking, calibration

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| DC offset tracking | `bb_dc_offset_tracking_en`, `rf_dc_offset_tracking_en` (AD, unverified); `hasDCOffsetMode` is declared (SP) | none; the chip defaults apply | DC spike control | Q7f |
| Quadrature (IQ) tracking | `quadrature_tracking_en` (AD, unverified) | none | image control | Q7f |
| Calibration modes | `calib_mode`, `ensm_mode` (AD, unverified) | none; the module has no calibration code (SO §6c) | manual calibration trigger | Q7f (owner decides) |
| Loopback / BIST | `loopback`, `bist_*` (AD, unverified) | none | self test; the TX is open, so a safe self-check | Q7g |

## Reference, time, sensors

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Reference clock | not in the module; `xo_correction`, external clock via device tree (AD, unverified) | none | external reference only by hardware | - |
| Temperature | `temp0` of the xadc via `listSensors` (SP 199-241); AD9361 `in_temp0_input` (AD, unverified) | none | read-only status | Q7f |
| Supply voltage, current, power | xadc and adm1177 sensors (SP) | none | read-only status | Q7f |
| Info | `info.*` (serial empty, SO §6a) | yes | libiio context attributes (`hw_serial`, firmware version, `fw_version`) are in `getHardwareInfo` (SP 102-107) but the plugin shows only the hardware key | Q7f |
| Network address, Ethernet | `uri` (`usb:` or `ip:`, SO §6a) | address only | none | - |

## Transmit and modes

| Function | Offers (source) | Plugin has | Gap | Step |
| --- | --- | --- | --- | --- |
| Transmit: generator, DDS tone | TX frequency 70 MHz-6 GHz, `writeStream`, the core's DDS (`cf-ad9361-dds-core-lpc`, SO §6a) | none by rule (SO §6c: TX ports end in open attenuators; no TX call) | signal generator | Q7g (owner decides) |
| IQ capture | `read_stream` CF32/CS16 | stream `iq` | views are Q10 | Q10 |
| Spectrum analyzer | plugin | stream `trace` | none | - |
| Zero span | from IQ in the plugin | not done | level vs time | Q3 |

## Summary

Complete: window, gain, streams, spectrum. Partial: bandwidth and sample rate (derived). Missing: AGC mode, DC/IQ tracking, RSSI, temperature and supply
sensors, user choice of bandwidth and rate, frequency (XO) correction, TX generator. Cost note: the module's `writeSetting` is empty, so most missing items
need libiio attribute access added to the `Soapy` seam (SO §2a) or a separate small libiio wrapper in the plugin. Surprise: SO §6b says "none is absent"
(every function the device reports is carried), true for the module's Soapy calls but not for the chip: the module exposes much less than the AD9361.
