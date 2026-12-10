# Hardware bench and hardware test rules

The instruments are connected to the development machine. Hardware tests may use them freely within the rules below.

## Instruments and connections

| Instrument | Connection | Address / identity | Notes |
| --- | --- | --- | --- |
| tinySA ULTRA+ ZS407, fw v1.4-200 | USB serial | USB `0483:5740`, product `tinySA4`, tty found in sysfs | an **antenna** is on its RF port |
| R&S FSH20 (options K40, K42, K43, K15, K16) | LAN (VPN) | `192.168.11.117`, SCPI on TCP port 5555 | port 2 → attenuator → port 1; over USB it is a network device (RNDIS) at `172.16.10.10`, so LAN covers both |
| Tektronix RSA507A (tracking generator) | USB (vendor library `libRSA_API.so`) | USB `0699:a500` | tracking generator → 30 dB attenuator → RF input |
| LibreVNA | USB, through LibreVNA-GUI's SCPI server | | port 1 → 3 dB attenuator → LibreSDR RX1A; not attached now |
| LimeSDR, LibreSDR, PlutoSDR | USB (SoapySDR) | | not attached now |

Serial ports change names between boots. Identify a port only by its USB identity in
`/sys/class/tty/ttyACM*/device/../{idVendor,idProduct,product}`. Ports that must **never be opened**: the LibreCAL
(product `LibreCAL`), the PlutoSDR console (product `PlutoSDR (ADALM-PLUTO)`), and an ST-Link when one is plugged in.

## Rules for every hardware test

1. **Inputs**: no receiver input gets more than −10 dBm.
2. **No emission over the air**: the tinySA generator stays off (its port has an antenna); an SDR transmits only when
   `RFBENCH_RF_LOOPBACK=1` says a cable and attenuator are fitted.
3. **Generators** used in a test stay at or below −20 dBm. FSH20 tracking generator: port 2 → 10 dB attenuator → port 1,
   at most 0 dBm allowed, tests use ≤ −20 dBm. RSA507A tracking generator: through 30 dB into its own input, at most
   0 dBm allowed, tests use ≤ −20 dBm. LibreVNA port 1: ≤ −20 dBm into the LibreSDR.
4. **Outputs off at the end** of every test, also when it fails (a fixture's teardown, not the test body).
5. **Time limit**: every hardware test has a CTest `TIMEOUT`; long ones carry the label `hw_long`.
6. **RSA507A**: the GNSS antenna power stays off.
7. **Processes** started by a test are stopped by PID, never by a name pattern.

These rules belong to the bench, not to the product: RFBench itself applies no limits.

## Running

Hardware tests carry the CTest label `hardware` and skip unless `RFBENCH_HARDWARE=1`:

```
RFBENCH_HARDWARE=1 ctest --preset native-linux -L hardware --output-on-failure
```

Per-device variables: `RFBENCH_FSH_HOST` (default none: the FSH tests skip; on this bench `192.168.11.117`). Devices on USB are found by discovery.
