# Plugin `librevna`: LibreVNA over its device protocol on USB

The plugin speaks to the LibreVNA itself, the USB device protocol of the firmware over libusb-1.0. LibreVNA-GUI takes no part at run time or in
tests; the one address is `librevna:<serial>[?record=<file>]`. The schema keeps its ids, kinds, units, tags and streams, so the web UI and its tests
change nothing; what the native protocol adds is the device status packets (§2) and the native zero span (§2d, §2e). Everything the GUI computes — the
S-parameters from the receiver values, the dBm levels with the device's amplitude corrections, the detector, the averaging and the trace modes — the
plugin computes itself, exactly as the GUI computes it (§2e, with the GUI source lines it follows). The plugin delivers uncalibrated data: the frame says
`uncalibrated` and `calibration.active` reads `None` (§4); calibration error correction is computed in the server ([protocol](../protocol.md#calibration)).

The plugin offers the log and power sweep, the dwell time, the acquisition limit, the signal ID, the DFT mode, the source/receiver correction flags, the
PORT2 analyzer trace, the reference in and out, the temperatures, the read-only frequency correction and the amplitude calibration tables, and the
settable analyzer point count (§2, §4); the compound device, the multi-device sync and the four stages are open future steps (§7). Tracking-generator
normalisation is data − memory; §4 says how the user does it and how the GUI's differs.

Sources. **FW** = the LibreVNA firmware at tag `v1.6.5` of github.com/jankae/LibreVNA (`Software/VNA_embedded/`);
it is the authority for every packet layout, because the `v1.6.5` firmware speaks protocol version 14 while **DP** (`Documentation/DeveloperInfo/Device_protocol_v13.tex`,
same tag) still describes version 13 and disagrees with the firmware on the configuration bitmaps and misses two fields (§2). **GUI** = LibreVNA-GUI
v1.6.5 (`Software/PC_Application/LibreVNA-GUI/`), the processing this plugin replicates. **recorded** = sessions recorded on the bench unit; what only a
bench measurement can settle is listed in §7.

## 1. Identity and discovery

- The device is a LibreVNA on USB: vendor `0x1209`, product `0x4121`, product string `VNA` (FW `usbd_desc.c:66`–`70`), a serial number, one
  custom-class interface with three bulk endpoints (FW `usb.c:8`–`10`: `0x01` OUT for protocol data from the host, `0x81` IN for protocol data from
  the device, `0x82` IN for the ASCII debug log; full speed, 64-byte packets, FW `usbd_def.h:125`). The bench unit has the udev rule
  `/etc/udev/rules.d/51-vna.rules` (`MODE 0666` for `1209:4121`), so the plugin
  opens it as the user without root. On Windows the device needs a WinUSB driver (for example with Zadig); the Windows path is unverified (§5).
- The LibreCAL (`1209:4122`) is another device: discovery never lists it and the plugin never opens it.
- Address, one form (`parse_address`, device model §1, gives the locator): `librevna:<serial>[?record=<file>]`, e.g. `librevna:209D30805532`. The
  serial is non-empty, letters and digits only; a locator with a `:`, an empty part or an option other than `record` is
  `Error{Code::invalid_argument}` naming the part. Pure function `Result<LibreVnaLocator> parse_librevna_locator(std::string_view)`,
  `struct LibreVnaLocator { std::string serial; }`. `record=<file>` wraps the packet link with the plugin's packet recorder (§2); an empty value is
  `host.data_directory()/session.jsonl`.
- Bench unit: serial `209D30805532`, hardware `1 Rev.B`, firmware `1.6.5`, which reports protocol version `14` (FW `Protocol.hpp:13`; the bench
  confirmation is §7 L1), 0–6 GHz, −40 to 0 dBm.
  The cabling: port 1 goes through a 3 dB attenuator to port 2 (`librevna_thru`).
- LibreVNA-GUI is not needed, not looked for and not started. The GUI and the plugin cannot hold the USB device at the same time: the interface is
  claimed exclusively (§2); whoever holds it first wins and the other gets `busy`.

### Discovery

`discover` opens no device and claims no interface (device model §10):

1. Each `context.usb` entry with vendor `0x1209`, product `0x4121` and a non-empty serial is listed `Found{"librevna:<serial>", "LibreVNA <serial>",
   <serial>, in_use}`, `in_use` when the address is in `context.open`.
2. A configured `librevna:<serial>` address is listed only through step 1 (its serial on the bus is the check, device model §10); a configured address
   whose serial is not on the bus is not listed, and a listed address is never duplicated.
3. No port is probed, no address guessed, no GUI checked.

## 2. Device protocol

### Framing and checksum (DP §3, FW `Protocol.cpp`)

The data traffic is a stream of bytes; every packet is:

| Field | Size | Content |
| --- | --- | --- |
| Header | 1 | `0x5A` |
| Length | 2, little-endian | the whole packet in bytes, header and checksum included |
| Type | 1 | the packet type (§2 table) |
| Payload | length − 8 | per type |
| CRC | 4, little-endian | CRC-32/ISO-HDLC — the zlib `crc32`: reflected, polynomial `0xEDB88320`, init `0xFFFFFFFF`, final XOR `0xFFFFFFFF` — over the header, length, type and payload |

All values are little-endian. **The one exception: `VNADatapoint` (type 27) carries `0x00000000` in the CRC field** — the firmware skips the
calculation because it would take about 18 µs per point at high IF bandwidths (FW `Protocol.cpp:147`); the decoder accepts a datapoint whose CRC
field is zero and drops one whose field is not. Decoding follows the firmware's own rules (FW `Protocol::DecodeBuffer`): bytes before a `0x5A` header
are skipped; a length below 8 (every field but the payload) or above the firmware's bound `sizeof(PacketInfo) × 2` ≈ 522 — its largest union member is
`FirmwarePacket` at 260 bytes — is an error, one byte is skipped and the scan resumes; a CRC mismatch drops one byte and resynchronises. The plugin's
decoder runs the same rules with its own generous length bound of 1024; the largest legitimate packet is a 32-value `VNADatapoint` at 308 bytes.
Encoding is the pure function `encode_packet(type, payload)`; decoding is `PacketDecoder::feed(bytes)` + `next_packet()`, which buffers a partial
packet between calls.

### Protocol version check

`DeviceInfo` carries `ProtocolVersion` at offset 0. The plugin implements **version 14**, the version the `v1.6.5` firmware reports (FW
`Protocol.hpp:13`, `Hardware.hpp:72`). Open reads `DeviceInfo` before anything else and refuses any other version with `Error{Code::unsupported}`
naming the version and the firmware it is written for. DP (v13) is stale against the firmware at the same tag — its bitmaps for the SweepSettings
and Generator configuration bytes and for the VNADatapoint description differ from the firmware structs (§3), and it misses `dwell_time` in
SweepSettings and `limits_maxDwellTime` in DeviceInfo — so the layouts in this document are the firmware's, field for field.

### USB transport

libusb-1.0, added with `find_package(PkgConfig)` + `pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)` in `plugins/librevna/CMakeLists.txt`
(a package one component uses is declared there; libusb has no CMake build of its own, so CPM does not fit); the CI installs `libusb-1.0-0-dev`
(`.github/workflows/ci.yml`). The link opens the device by VID/PID and the serial of the address, claims interface 0 and talks to the bulk endpoints;
a failing claim (another program holds the device) is `Error{Code::busy}`, a missing permission is `Code::io_error` with a hint at the udev rule, a serial that is not on the bus and a device that is gone during a transfer is `Code::disconnected`, any other
libusb failure `Code::io_error` with `libusb_strerror` in the message. Everything runs on the device thread (device model §4.1): sends are blocking
bulk transfers on `0x01` (1 s timeout), every wait reads `0x81` in slices of at most 20 ms and checks `stop_requested()` in every slice, and `0x82`
(the debug log) is read and dropped in the same slices — the firmware resets its transmit FIFO when neither IN endpoint has been read for 100 ms (FW
`usb.c connection_okay`), so the plugin never leaves it unread for longer. A partial packet that has not grown for 250 ms is dropped and the decode
resynchronises (the FIFO reset can cut a stream mid-packet). `?record=` wraps the link: every packet sent and every packet received goes to the jsonl
(§5 Recordings).

### Packets

The plugin sends and receives these packets (types per FW `Protocol.hpp:573`; directions per DP §4). A command packet is answered with `Ack` (7, no
payload) when the firmware handled it, `Nack` (10) when it did not — a `Nack` is `Error{Code::device_error}`. The firmware drops a packet — an `Ack`
with it — when its 6 KB transmit FIFO is full (FW `usb.c:244`, observed on the bench 2026-12-13): a command whose `Ack` has not arrived after 5 s is
sent once more before the timeout is an error; a request whose data packet has not arrived 5 s after its `Ack` is likewise sent once more (the
calibration table reads are not). Every packet the plugin sends is idempotent to a second send. The request packets answer with
`Ack` first and then their data packets — the two calibration reads answer with one packet per table point (FW `App.cpp:237`–`244`, `Cal.cpp:107`–
`127`). A settings packet without the standby bit starts a sweep; the device repeats the sweep on its own until `SetIdle` (FW `App.cpp:329`,
`VNA.cpp:427`, `SpectrumAnalyzer.cpp:485`), which is the native continuous mode. A settings packet with the standby bit (network analyzer only)
configures the sweep and waits; `InitiateSweep` (32) runs one sweep of it and the device waits again (FW `VNA.cpp:325`–`341`, `App.cpp:186`–`195`) —
the plugin does not use this flow: armed single sweeps measured on the bench 2026-12-14 stay on the normal flow (§2d). `DeviceStatus` (25) also arrives on its own: every second while the
device is idle or generating, every tenth point in the analyzer sweep and at the end of every network analyzer sweep (the status update flag is on by
default, FW `Hardware.cpp:24`, `Hardware.cpp:486`); the plugin never sends `StartStatusUpdates` (31) or `StopStatusUpdates` (30) and reads the
packets passively.

| Type | Name | Dir | Payload | Used for |
| --- | --- | --- | --- | --- |
| 15 | `RequestDeviceInfo` | H→D | — | open: identity and limits (§2b) |
| 5 | `DeviceInfo` | D→H | 57 (v14) | protocol version, firmware, hardware, the limits of §2a, `num_ports` |
| 26 | `RequestDeviceStatus` | H→D | — | read: a fresh status (§2c) |
| 25 | `DeviceStatus` | D→H | 6 sent (the union's largest member); hardware 1 uses the first 4: status bits + 3 temperatures | `status.pll_unlocked/level_error/adc_overload` (bits: 3 source locked, 4 LO1 locked, 5 ADC overload, 6 unlevel, FW `Protocol.hpp:222`) and `temperature.source/lo/cpu` (FW `Hardware.cpp:340`–`372`) |
| 20 | `SetIdle` | H→D | — | stops every acquisition and switches every output off (§2b, §2c, §2d); it also ends a standby wait (FW `Hardware.cpp:251`–`270`) |
| 11 | `Reference` | H→D | 5: `ExtRefOuputFreq` (4, Hz, 0 disables the output), config byte (bit 0 switch to external when a signal is detected, bit 1 force external; FW `Protocol.hpp:186`) | `clock.source` and `reference.output` (§2c); the firmware keeps it in RAM only and applies it at the next reference update (FW `App.cpp:138`–`145`, `Hardware.cpp:378`–`429`) — it stores nothing from it |
| 2 | `SweepSettings` | H→D | 31 | starts a network analyzer sweep; `Ack`, then a `VNADatapoint` per point (the standby bit stays 0, §2d) |
| 27 | `VNADatapoint` | D→H | 12 + 9 per receiver value, CRC field zero | one sweep point: frequency (or µs in zero span, the same 8 bytes; in a power sweep the frequency is the fixed stimulus frequency), stimulus level in 1/100 dBm (2) — the point's power in a power sweep (FW `VNA.cpp:391`), point number (2), then **three arrays of equal length** (FW `Protocol.hpp:48`–`79`): all real parts (4 each), all imaginary parts (4 each), all description bytes (1 each); the count is `(payload − 12) / 9`. A description byte: stage in bits 5–7, source bits `P1 0x01`, `P2 0x02`, `P3 0x04`, `P4 0x08`, `REF 0x10` (FW `PacketConstants.h:42`); hardware 1 sends the port 1, port 2 and reference value of every stage, the reference value carrying all port bits (`0x13` in stage 0, FW `VNA.cpp:377`) |
| 32 | `InitiateSweep` | H→D | — | runs one sweep of the last `SweepSettings` when it carries the standby bit; `Ack`, `Nack` when the device is not configured for standby (FW `App.cpp:186`–`195`) — and an `Ack` without a sweep when it is configured but not waiting (§3); the plugin never sends it — the standby flow is not adopted (§2d) |
| 13 | `SpectrumAnalyzerSettings` | H→D | 34 | starts an analyzer sweep; `Ack`, then a `SpectrumAnalyzerResult` per point |
| 14 | `SpectrumAnalyzerResult` | D→H | 26 | one sweep point: the four port levels as floats (1.0 = 0 dBm; the device applies the receiver correction to every port it reports, FW `SpectrumAnalyzer.cpp:463`–`467`), frequency or µs in zero span, point number |
| 12 | `Generator` | H→D | 11 | generator mode: frequency, level in 1/100 dBm, configuration byte (bits 0–2 port, 0 = off; bit 3 amplitude correction) |
| 16 | `RequestSourceCal` | H→D | — | read: the stored source amplitude calibration table; `Ack`, then one `SourceCalPoint` per point, up to `limits_maxAmplitudePoints` (64, FW `Hardware.hpp:88`) (FW `App.cpp:237`–`240`, `Cal.cpp:107`–`123`) |
| 17 | `RequestReceiverCal` | H→D | — | read: the stored receiver amplitude calibration table; the same answer with `ReceiverCalPoint` (FW `App.cpp:241`–`244`) |
| 18/19 | `SourceCalPoint` / `ReceiverCalPoint` | D→H (write H→D: never send) | 14: `totalPoints`, `pointNum` (1 each), frequency (4, **LSB 10 Hz**), port 1 and port 2 correction (2 each, **LSB 0.01 dB**), port 3 and port 4 correction (2 each — trailing fields hardware 1 never fills: the firmware sends port 1/2 only, FW `Protocol.hpp:519`–`527`, `Protocol.cpp:109`–`110`, `Cal.cpp:112`–`116`) | the table rows of `calibration.source` / `calibration.receiver` (§2c); the plugin reads port 1/2 and ignores port 3/4 |
| 21 | `RequestFrequencyCorrection` | H→D | — | read: the stored frequency correction; `Ack`, then `FrequencyCorrection` (FW `App.cpp:253`–`261`) |
| 22 | `FrequencyCorrection` | D→H (write H→D: never send) | 4: the correction in ppm (float) (FW `Protocol.hpp:529`) | `frequency.correction` (§2c); the firmware applies it to every synthesized frequency while the internal reference is in use (FW `Cal.cpp:153`–`160`) |

The configuration bytes and bitmaps, exactly as the firmware struct lays them out (FW `Protocol.hpp:155`, `:470`, `:192`):

- `SweepSettings`: `f_start` (8), `f_stop` (8), `points` (2), `if_bandwidth` (4), `cdbm_excitation_start` (2, 1/100 dBm), configuration (1: bit 0
  standby, bit 1 sync master, bit 2 suppress peaks, bit 3 fixed power, bit 4 log sweep, bits 5–6 sync mode), `stages` (2: bits 0–2 stage count minus
  one, bits 3–5 port 1 stage, bits 6–8 port 2 stage, bits 9–11 port 3, bits 12–14 port 4), `cdbm_excitation_stop` (2), `dwell_time` (2, µs).
- `SpectrumAnalyzerSettings`: `f_start` (8), `f_stop` (8), `RBW` (4), `pointNum` (2), configuration (2: bits 0–1 window, bit 2 signal ID, bits 3–5
  detector, bit 6 DFT, bit 7 apply receiver correction, bit 8 tracking generator enable, bit 9 apply source correction, bits 10–11 tracking generator
  port minus one, bits 12–13 sync mode, bit 14 sync master), `trackingGeneratorOffset` (8, Hz), `trackingPower` (2, 1/100 dBm).
- `Generator`: `frequency` (8), `cdBmLevel` (2), configuration (1).

The plugin sends: sync mode 0 and sync master 0 (the multi-device sync stays a future step, §7); the standby bit 0 everywhere — the standby flow is not adopted (§2d); the log sweep bit from `sweep.spacing`, the dwell time from `dwell_time`, the suppress peaks and fixed power bits
from `sweep.suppress_peaks` and `sweep.fixed_power` with the GUI's derivation (§2e); the signal ID bit from `signal_id`, the DFT bit derived from
`dft_mode` exactly as the GUI derives it, and the correction bits from `apply_receiver_correction` and `apply_source_correction` (§2e); the detector,
window, point count, tracking generator and ports from the schema (§4); in generator mode the amplitude correction bit 1, exactly as the GUI sets it
(GUI `librevnadriver.cpp:607`) — there is no parameter for it and the source table it applies is readable (`calibration.source`, §2c).

**Never send** (the list of §5): `ClearFlash` (8), `FirmwarePacket` (6), `PerformFirmwareUpdate` (9), `ManualControl` (4) and the host-to-device
direction of `SourceCalPoint` (18), `ReceiverCalPoint` (19) and `FrequencyCorrection` (22) — the writes of the stored firmware, calibration and
correction tables and the manual hardware control. The guard `is_never_sent(PacketType)` runs before every send. Sends that are not on the
list: `Reference` (the firmware keeps it in RAM only and stores nothing from it, FW `Hardware.cpp:378`–`380`) and the three read requests
(`RequestSourceCal`, `RequestReceiverCal`, `RequestFrequencyCorrection`; the firmware answers and changes nothing, FW `App.cpp:237`–`261`). The plugin
never sends `InitiateSweep` (32) — the standby flow is not adopted (§2d) — nor `SetTrigger` (28) or `ClearTrigger` (29), which drive the
protocol sync of several devices (a future step, §7) — nor `RequestDeviceConfiguration`, `ResetDeviceConfiguration` or `PerformAction` (service use;
the firmware answers `PerformAction` with a `Nack` at v1.6.5, FW `App.cpp:299`–`302`).

## 2a. Limits

Read once at open from `DeviceInfo`: frequency `limits_minFreq`..`limits_maxFreq` (0–6 GHz), stimulus and output level `limits_cdbm_min/100`..
`limits_cdbm_max/100` dBm (−40..0), IF bandwidth `limits_minIFBW`..`limits_maxIFBW` (6..50000 Hz), RBW `limits_minRBW`..`limits_maxRBW` (13..111500
Hz), points `limits_maxPoints` (4501), `num_ports` (2), `limits_maxDwellTime` (10239 µs, the dwell time's upper limit). The firmware constants agree with the
recorded GUI values (FW `Hardware.hpp:72`). The plugin enforces no limit of its own: it clamps every value exactly where the GUI clamps it (§2c: the
frequency edges, the IF bandwidth, the RBW, the points 2..`maxPoints` in both sweep modes, the levels −40..0 dBm, `generator.offset`, the dwell time
0..`limits_maxDwellTime` — the GUI clamps it to `Limits.VNA.maxDwellTime`, GUI `vna.cpp:1291`–`1295`, and to the field's µs range, GUI
`librevnadriver.cpp:505`–`511`) and sends what the device takes. A device reporting `hardware_version` other than 1 or `num_ports` other than 2 is
`Error{Code::unsupported}` at open — the schema describes the two-port hardware 1 unit.

## 2b. Open and close

`Driver::open` parses the address, opens the link (§2) and calls
`Result<std::unique_ptr<device::Device>> open_librevna(std::unique_ptr<PacketLink> link, device::Host &host, device::Progress &progress,
LibreVnaOptions options = {})`, with `struct LibreVnaOptions { std::chrono::milliseconds stall_limit{60000}; }` — the only knob left: how long a sweep
may stay silent before it is abandoned. Every wait of open checks `progress.stop_requested()` (a cancelled open closes the handle and changes nothing).

**Open and close change nothing on the device**: open reads; close sends nothing at all.

Open sends exactly two command packets, both reads:

1. `RequestDeviceInfo` → `Ack`, `DeviceInfo`. The protocol version check (§2) runs here; the limits, the firmware version (`FW_major.FW_minor.FW_patch`)
   and the hardware string (`1 Rev.B`) are copied. `Schema::device_label` is `LibreVNA <hardware> (firmware <fw>)`, e.g.
   `LibreVNA 1 Rev.B (firmware 1.6.5)` — the label names the device, not any application beside it.
2. `RequestDeviceStatus` → `Ack`, `DeviceStatus`: the status copy (§2c).

Then a **100 ms observation window**: the link is read passively (no packet is sent). `VNADatapoint` packets mean the device still sweeps the network
analyzer from a session that ended without `SetIdle`: mode `network_analyzer`, `sweeping` true. `SpectrumAnalyzerResult` packets: mode `analyzer`,
`sweeping` true. Anything else or nothing: mode `network_analyzer` (the plugin's default) and `sweeping` false. The device does not report its mode or
its running state (§3); this observation is the only moment the plugin looks.

The settings copies start at the values the GUI session recorded 2026-12-12 held — the same window and point counts a fresh GUI starts at, but its
excitation and generator level defaults are −10 dBm (GUI `preferences.h:266`, `:275`): network analyzer 1 MHz–6 GHz, 501 points, IF bandwidth 1 kHz,
stimulus −40 dBm, average 1, `s_parameters.select` `forward` (the plugin's choice: port 1 only);
analyzer 950–1050 MHz, `rbw.auto` on (111.5 kHz at that span), `kaiser`, `peak`, `clear_write`, average 1, tracking generator off at −20 dBm, offset 0, port 1; generator
1 GHz, −40 dBm (the recorded session; the startup default is −10 dBm), port 1 (a plugin default), output off. `continuous` true, nothing armed,
settings sequence 1, schema built for the observed (or default) mode.

**Close** (the `Device` destructor): sends nothing — no `SetIdle`, no disconnect packet. It drops the buffered input, releases interface 0, closes the
handle and ends the libusb context; it returns within 200 ms, also during a sweep. The consequence of that rule: a device left sweeping keeps
sweeping and a generator left on keeps outputting after close, until the next open's first write or acquire takes it over; every hardware test
switches its outputs off in its teardown (§5), and the stimulus levels stay inside the bench rules.

## 2c. Read, write, run

- `read(ids)` — the device reports nothing but its status, so the answer comes from the plugin's copies of what it sent (device model §4.2), except:
  `status.*` and `temperature.*` and `read({})` send `RequestDeviceStatus` and update the copies first; `calibration.source` and `read({})` send
  `RequestSourceCal` and collect the table it answers with (one `SourceCalPoint` per point, the first naming `totalPoints`); `calibration.receiver`
  and `read({})` do the same with `RequestReceiverCal`; `frequency.correction` and `read({})` send `RequestFrequencyCorrection` and update the copy
  with the `FrequencyCorrection` packet; `mode` and `sweeping` answer the copies (the mode last set or
  observed at open, `sweeping` true from a settings packet until `SetIdle`, §2d; a `changed` event says `sweeping` true when a sweep starts and false
  when none follows); `calibration.active` answers `None`
  always (§4). A pending sweep stays
  pending; datapoints that arrive during a read join its accumulator (§2d). An id that the current mode's schema does not have is
  `Error{Code::invalid_argument}`. A calibration table without points answers no point packet: the read takes the 5 s limit and the table is empty; a
  table that stops short of its `totalPoints` is `Error{Code::timeout}`.
- `write` applies the entries in the order below; results are in request order. An entry is `rejected` with a message naming the id and the reason when
  its id is unknown or read-only, its value has the wrong type, is not finite or is not one of its choices,
  or it belongs to another mode than the current one's (a `mode` entry in the same write counts, so a write may switch the mode and
  write the new mode's settings). A number outside its range is `coerced` to the limit the GUI's setter would clamp to (§2a: frequency edges, IF
  bandwidth, RBW, points 2..`maxPoints`, levels −40..0 dBm, `generator.offset` −`maxFreq`..`maxFreq`, `dwell_time` 0..`limits_maxDwellTime`,
  `acquisition.limit` 0..65535, `trace[1].average_count` 1..65535, `generator.frequency` and `sweep.stimulus_frequency` to the frequency edges); the read-back is the copy, so a clamped entry
  reports `coerced` with the value the plugin now holds. A refused packet (`Nack`) makes its entries `rejected` with the `Nack`, and the plugin keeps the values it held.
- Order: (1) `mode`; (2) `s_parameters.select`, `trace[2].enabled`; (3) the window; (4) the settings of the mode in the order of the schema, so
  `rbw` stands before `rbw.auto`; (5) `clock.source`, `reference.output`; (6) `continuous`, `acquisition.limit`: copy only.
- **Mode.** The entry switches the copy and sends `SetIdle` — the device stops every acquisition and switches every output off — and the copy's
  `generator.output` follows to false (in generator mode that value is the live output state; in analyzer mode the tracking generator's enable
  resets with the mode); the acquisition limit's count starts over; the schema changes (device model §7). No settings packet is sent: the new mode's
  settings travel with its next sweep (§2d).
- **RBW.** While `rbw.auto` is on (the default) `rbw` follows the window: a hundredth of the span, at least 100 Hz, inside the device's range; 10 kHz
  in zero span. A written `rbw` turns `rbw.auto` off; `rbw.auto` off keeps the RBW it has.
- **Failed writes.** A write that fails partway keeps what was done: after a mode switch or a channel change the schema is the new one at once and the
  next `acquire` reports `schema_changed`; the reference copies keep their old values when the `Reference` packet was not confirmed.
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on the held window exactly as before: one pair of edges,
  `start` keeps the stop, `stop` keeps the start, `center` keeps the span, `span` keeps the center; an inverted window collapses with the written edge
  winning (`plan_window`, unchanged); edges clamp to `MINF`..`MAXF` and round to 1 Hz; a negative `sweep.span` rejects every window entry. The device
  has no window rule of its own — the plugin computes the window and sends the edges in the settings packet. The window is the frequency sweep's; while
  `sweep.type` is `power` the packet carries the stimulus frequency and the power endpoints instead (§2d).
- **Pending sweep.** A write with an entry of a `shapes_data` parameter first sends `SetIdle` when the device is not idle (§2d) and
  drops the pending cycle
  (device model §4.2); in continuous operation the next `acquire` starts a new one with the new settings.
- **`s_parameters.select`** (network analyzer mode): `forward` measures `s11`, `s21` and excites port 1 only; `full` adds `s12`, `s22` and excites
  both ports (§2e); `reverse` measures `s12`, `s22` and excites port 2 only, leaving port 1 quiet, in the time of a forward sweep (bench 2026-12-24,
  501 points, IF bandwidth 1 kHz: 0.78 s forward and reverse, 1.31 s full). The change is a copy update plus a schema change (the stream's channels); there are no GUI traces to create any more.
- **`trace[2].enabled`** (analyzer mode): the copy update adds or removes the channel `trace[2]` of the stream `spectrum` — a schema change, as the
  sim's `trace[2].enabled` does (sim.md §4); the device reports port 2 in every result either way (§2e).
- **Reference.** `clock.source` and `reference.output` update the copies and send **one** `Reference` packet with both (the packet carries the
  output frequency and the two input bits: external forced, automatic switching; the firmware applies it at its next reference update and stores
  nothing, FW `App.cpp:138`–`145`, `Hardware.cpp:378`–`429`). The device reports no reference setting back, so the copies answer the reads and start
  at the device's power-on state: internal, output off.
- **Generator mode.** `generator.frequency`, `generator.level`, `generator.port`, `generator.output` update the copy and then send **one**
  `Generator` packet with all four values (the packet is the setter: frequency, level in 1/100 dBm, port 0 when the output is off, amplitude
  correction bit 1 as the GUI sets it). The output stays on until the next `Generator` packet or `SetIdle` — close does not switch it off (§2b). A packet that switches the output on and gets no
  `Ack` is followed by `SetIdle`, and the write fails. An off that is not confirmed is not off: after an unanswered switch-off, or when that `SetIdle`
  fails too, `generator.output` reads on.
- **Analyzer mode.** The tracking generator (`generator.output/level/offset/port`) lives inside `SpectrumAnalyzerSettings`: the write updates the
  copy, and the generator is on only while an analyzer sweep runs with the enable bit set. `generator.output` reads the copy; an idle stop (`SetIdle`,
  §2d) switches the emitted tone off while the copy's enable stays until the next sweep or a mode switch.
- **Read-back.** A write ends with the copies as read-back: an entry whose value differs from the request (`|a − b| ≤ 1e-6 + 1e-9·|a|`) is `coerced`
  with it. `changed` has every value that differs from the copy before the write. The settings sequence rises by one when the write sent a command for
  a `shapes_data` parameter or one of them changed. `schema_changed` is true after a mode switch, after a `s_parameters.select` change and after a
  `trace[2].enabled` change.
- `run("single_sweep")` sets `armed` and starts the acquisition limit's count over (§2d) and returns; in the generator mode and for any other action it
  is `Error{Code::invalid_argument}`.

## 2d. acquire

`acquire` delivers one frame per acquisition cycle. With `continuous` true a new cycle starts as soon as the last frame is delivered; with
`continuous` false a cycle starts when `armed`; with neither it does a read pass of at most 50 ms (status packets that arrived join the copies,
changes go to `sink.changed`) and returns — the runner calls it again after 1 s (device model §4.5). With `continuous` true and `acquisition.limit`
above 0 the plugin stops after it has delivered that many frames: the device is idle by then (the cycle ended with `SetIdle`), no new cycle starts and
`acquire` does its read passes — a count that a write of `acquisition.limit` or `continuous`, a mode switch or an arm starts over (§2c). The generator
mode does the same: it delivers no frames.

**The cycle.** Start: when the device is not idle, `SetIdle` (a sweep a session left running is dropped, the stale datapoints are discarded); then
the mode's settings packet is sent from the copies (§2e for the field values) — it switches the device into the mode and starts the sweep. The
pending cycle records: start time (host clock), settings sequence, the settings copy and its provenance, the channel list, and an accumulator of
`average_count` passes. Wait: read packets in slices of at most 20 ms, checking `stop_requested()` in every slice.

**The armed single sweep runs on the flow above; the firmware's standby flow is not adopted.** An armed cycle sends the mode's settings
packet without the standby bit, the device runs the sweep, and the cycle ends with `SetIdle` like every cycle. The standby flow (settings packet with
the standby bit, then `InitiateSweep` per pass, no `SetIdle` at the cycle end) is not adopted: the bench measurement of 2026-12-14 had two of its three
test runs die mid-sweep — the device stopped delivering after point 49 and after point 98 of 101, then sent nothing at all (no datapoints, no
`DeviceStatus`), and the stall limit ended the cycle with `SetIdle`; both stalls had the packet recorder on the link, whose per-packet flush slows the
host's reads, and the run without it completed five armed sweeps in 0.46 s (the skip-setup path, ~0.05 s a sweep — the latency the flow promises,
against the ~5.26 s the normal flow's logged median shows, dominated by the documented cycle-end `SetIdle` re-send of §2). Which of the two — the recorder's
read pacing or the flow itself — caused the stalls is not settled on the bench; a flow that kills two of three sweeps is not adoptable at any latency,
and LibreVNA-GUI never sends `InitiateSweep` (no match in its sources at v1.6.5), so no host software exercises the path. The plugin therefore never
sends the standby bit and never sends `InitiateSweep` (32); the firmware keeps both, and the flow stays a documented quirk (§3).

- `VNADatapoint` / `SpectrumAnalyzerResult`: the point joins the accumulator at its `pointNum` (§2e). When the last point of a pass arrives
  (`pointNum` = points − 1) the pass is complete; after `average_count` passes the cycle ends: `SetIdle` (the device goes idle, the stimulus off),
  the frame is built and delivered, and the pending cycle is dropped.
- `DeviceStatus`: the status copy updates; a value that differs from the last reported one goes to `sink.changed(status ids, sequence)`. The three
  temperatures update their copies with every status packet and carry no `changed` event (they move with every packet; the reads answer them).
- `Ack`, `Nack`: ignored (a command's own `Ack` is consumed by the sender).
- Progress: every 250 ms, `report((passes·points + point) / (average_count·points), "sweeping")`.
- **Partial frames** (analyzer): until the first complete sweep after a `shapes_data` write, every progress tick also delivers a frame with `complete`
  false: the whole window as its `x`, NaN at the points that have not arrived. Later sweeps deliver complete frames only. Zero span has none (its
  `x` is the device's times).
- A failing transfer drops the cycle and `acquire` returns its error.
- Stall: no packet at all for `stall_limit` (60 s): best-effort `SetIdle`, `Error{Code::timeout}`, the cycle is dropped.
- `pause`: return at once, the cycle stays pending and **the device keeps sweeping** (pause does not abort); the next `acquire` collects it.
- `idle`: `SetIdle` when a cycle is pending or the device runs, the cycle is dropped, return.
- `close`/`cancel`: return `Error{Code::cancelled}` at once, dropping the cycle; the destructor closes the handle (§2b).

**Frames.** Analyzer mode: stream `spectrum`, the channel `trace[1]` and, with `trace[2].enabled`, the channel `trace[2]` (the port 2 level of the
same results, §2e), unit `dBm`, `x` a `Grid` from the first to the last frequency and unit `Hz` (the
firmware computes every point's frequency in integer Hz, `SpectrumAnalyzer.cpp:458`, `VNA.cpp:61`: the plugin builds the `Grid` from the first and last
reported frequency, and every point's frequency lies on it within 1 Hz); `sweep.points` points (the device bins its samples into the `pointNum` the
plugin asked for, FW `SpectrumAnalyzer.cpp:262`–`266`; the schema's default is the 1001 the GUI asks for at spans of 1 kHz and above, GUI
`librevnadriver.cpp:556`–`561`). Network analyzer mode: stream `s_parameters`, channels `s11`, `s21`
(and `s12`, `s22` with `full`), complex linear, unit `""`, `x` in `Hz` — a `Grid` from the first to the last frequency while the point frequencies lie
on one (a linear sweep), the list of the device's frequencies otherwise (a log sweep, `sweep.spacing` `log`; the firmware computes them per point, FW
`VNA.cpp:59`–`76`) — or, while `sweep.type` is `power`, in `dBm`: the firmware walks
`cdbm_excitation_start` to `cdbm_excitation_stop` across the points and reports every point's power in the datapoint's `cdBm` field (FW `VNA.cpp:226`,
`:391`), and the plugin builds the axis from those values (a `Grid` when they lie on one within 0.02 dB, the list otherwise — device model §5: `x` in
`dBm` for a power sweep). **Zero span** (`sweep.start` = `sweep.stop`; the firmware's own rule
for the network analyzer mode additionally requires `cdbm_excitation_start == cdbm_excitation_stop`, FW `VNA.cpp:217`, which the plugin's single stimulus
level always satisfies — while `sweep.type` is `power` the rule is the power endpoints' equality): the device reports the time since the first point in µs (`VNADatapoint.frequency`/`SpectrumAnalyzerResult.frequency` is the
`us` union member, FW `VNA.cpp:379`, `SpectrumAnalyzer.cpp:447`); the frame's `x`
is that list of times in seconds (`Axis` points, unit `s`) — zero span is native where the protocol offers it: the
device model §6 `Grid{0, sweep_time, count}` form prescribes a `sweep_time` parameter this device does not carry (§4, "Not offered"), and the
device's own timestamps are the native axis. Both sweep modes deliver it. `provenance` carries every `shapes_data` value of the cycle start;
`settings_sequence` the sequence at the start; `overload` the latest `ADC_overload` status bit; `uncalibrated` true in the network analyzer mode
(there is no error correction anywhere in the plugin), and in the analyzer mode while `apply_receiver_correction` is off (the device applies
the stored table only with the bit, §2e); false in the analyzer mode otherwise; `complete` false when a pass lost points (a dropped USB
transfer; the frame carries the points that arrived, at their `pointNum` positions) and in the partial frames; `gap` stays false.

## 2e. What the plugin computes (the GUI's lines it follows)

- **S-parameters** from the receiver values, exactly as the GUI assembles them (GUI `librevnadriver.cpp:764`–`796`): for every excited port `j` with
  its stage `s_j` (from `s_parameters.select`: `forward` excites `{1}`, stage count 0; `full` excites `{1, 2}`, port 1 in stage 0, port 2 in stage 1, `reverse` excites `{2}` alone in stage 0, port 1 in stage 1 —
  GUI `librevnadriver.cpp:490`–`520`, `vna.cpp:1990`–`2009` with `tracemodel.cpp:229`): `S_ij = receiver(i, stage s_j) / reference(j, stage s_j)`,
  both found by the firmware's own lookup (FW `Protocol.hpp:81`–`97`: the description byte's stage field equals `s_j` and its source bits contain the
  port bit and, for the reference, bit 4; first match in packet order wins). The reference value of hardware 1 carries all port bits (`0x13` in stage
  0, FW `VNA.cpp:377`), so the mask `(1 << port) | 0x10` matches it for both ports. `i` runs over the device's ports (2). No calibration is applied:
  the GUI's `cal.correctMeasurement` (GUI `vna.cpp:1063`) is error correction, which the server computes; the plugin delivers the raw
  ratio, and the frame says `uncalibrated`.
- **SA levels** in dBm: the device's float is a voltage scaled so that 1.0 = 0 dBm (GUI `devicedriver.h:390`–`392`), and the GUI displays
  `20·log10` of it (`util.h:30`–`35`); the plugin does the same. The firmware scales the raw ADC magnitudes by `/253e6` (FW
  `SpectrumAnalyzer.cpp:460`–`462`) — an empirical constant inside the device's own number, not the plugin's business. Every result carries the four
  port levels (FW `Protocol.hpp:495`–`511`); the plugin maps port 1 to `trace[1]` and, with `trace[2].enabled`, port 2 to `trace[2]` through the same
  `20·log10` — the GUI's SA traces are per port the same way (GUI `librevnadriver.cpp:806`–`807`, `spectrumanalyzer.cpp:1286`–`1291`).
- **Amplitude corrections** are the device's stored tables, applied by the firmware, never written by the plugin: with the `ARC` bit (apply receiver
  correction) the firmware multiplies the port levels by `10^(correction/100/20)` at the point's frequency, interpolating the stored table (FW
  `SpectrumAnalyzer.cpp:463`–`467`, `Cal.cpp:71`–`97`, correction points in 10 Hz steps, the corrections in 0.01 dB — `Cal.cpp:15`–`20`); the GUI
  always sets `ARC` (GUI `librevnadriver.cpp:572`), so the plugin's copy starts at true and `apply_receiver_correction` carries the choice. With
  the `ASC` bit the firmware adds the source correction to the tracking generator's level (FW `SpectrumAnalyzer.cpp:90`); the GUI never sets it, so the
  copy starts at false and `apply_source_correction` carries the choice. With the generator's `AC` bit the firmware adds the source correction to the
  output level (FW `Hardware.cpp:272`–`279`, `Generator.cpp:30`); the GUI always sets it (GUI `librevnadriver.cpp:607`) and the plugin keeps setting it
  (no parameter — the schema offers the ASC/ARC choice and the table reads). The tables are readable (`calibration.source`,
  `calibration.receiver`, §2c); their write direction stays on the never-send list (§2, §5).
- **Signal ID** (analyzer, `signal_id`, the configuration bit 2): the firmware samples every point with six or eight LO and ADC prescaler
  combinations and keeps the smallest level per bin across them, which moves the aliased images out of the measurement and removes them (FW
  `SpectrumAnalyzer.cpp:294`–`306`, `:338`–`364`, `:380`–`495`); the GUI's driver default is on (GUI `librevnausbdriver.cpp:29`) and the schema's
  default is the GUI's. The plugin sends the bit; the device does the sampling, so a sweep with signal ID on takes six to eight times as long per point
  (the sampling steps, FW `SpectrumAnalyzer.cpp:294`–`306`; the durations with the bit on are what `ALibreVnaSweepsTheAnalyzerOnce` logs, L2). §6
  compares the two with the bit on in both.
- **DFT mode** (analyzer, `dft_mode`, the configuration bit 6): the GUI computes the bit as its `SAUseDFT` setting (default on, GUI
  `librevnausbdriver.cpp:32`) and the RBW limit (default 3 kHz, `librevnausbdriver.cpp:33`): the bit goes out only with the tracking generator off, a
  non-zero span and `RBW ≤ SARBWLimitForDFT` (GUI `librevnadriver.cpp:568`–`571`); the plugin derives it the same way from the copies, so at the
  schema's default RBW of 10 kHz the bit is off as before. The device computes the DFT in the FPGA over up to 30 kHz of spacing (FW
  `SpectrumAnalyzer.cpp:308`–`323`).
- **Sweep spacing and type** (network analyzer): the log sweep bit comes from `sweep.spacing` in every type — the GUI clears it in a power sweep (GUI
  `vna.cpp:2043`), which changes nothing while the two edges are equal (FW `VNA.cpp:167`), so the plugin keeps the bit as the copy sets it (the firmware
  interpolates the point frequencies logarithmically, FW `VNA.cpp:59`–`76` — inert while `f_start == f_stop`, as in a power sweep);
  `sweep.type` `power` sends the stimulus frequency as both edges and `sweep.power_start`/`sweep.power_stop` as `cdbm_excitation_start`/`_stop` (GUI
  `vna.cpp:2037`–`2044`); the firmware walks the power across the points and reports it per point (FW `VNA.cpp:226`, `:391`), and the frame's `x` is
  that axis in dBm (§2d). The frequency window and `generator.level` are inert while the type is `power`, the power parameters and the stimulus level
  inert while it is `frequency`.
- **Fixed power and suppress peaks** (network analyzer, `sweep.fixed_power`, `sweep.suppress_peaks`): the GUI derives the fixed power bit as
  `VNAAdjustPowerLevel || dBmStart != dBmStop ? 0 : 1` (GUI `librevnadriver.cpp:513`, the setting defaulting to off, `librevnausbdriver.cpp:31`) — the
  plugin derives it as `sweep.fixed_power` and the two excitation levels' equality, which is the same bit at the GUI's defaults; suppress peaks goes
  out as the parameter (the GUI's setting defaults to on, `librevnausbdriver.cpp:30`). The firmware holds the attenuator and source power across the
  sweep with the bit set and adapts them per point without it (FW `VNA.cpp:271`–`282`).
- **Dwell time** (network analyzer, `dwell_time`): the firmware adds it to the PLL settling delay as the per-point settling time (FW `VNA.cpp:179`);
  the plugin clamps it to `limits_maxDwellTime` because the firmware's own clamp runs on the previous settings and never on the packet's (§3).
- **Temperatures**: the device reports the source PLL, LO1 and MCU temperatures in degrees Celsius with every `DeviceStatus` packet (FW
  `Hardware.cpp:340`–`372`, `Protocol.hpp:232`–`234`; the GUI shows them as °C, GUI `librevnadriver.cpp:373`–`380`); the plugin maps them to
  `temperature.source/lo/cpu` (§2c).
- **Frequency correction** (`frequency.correction`): the read returns the device's stored TCXO correction in ppm (FW `Cal.cpp:174`–`176`,
  `App.cpp:253`–`261`); the firmware applies it to every synthesized frequency while the internal reference is in use (FW `Cal.cpp:153`–`160`,
  `VNA.cpp:227`, `SpectrumAnalyzer.cpp:60`). The write direction is a stored calibration: never send (§2).
- **Reference** (`clock.source`, `reference.output`): the `Reference` packet carries the output frequency in Hz (0 disables it) and the two input
  bits — `internal` sets both to 0, `external` forces the external input, `auto` sets the automatic switch (FW `Protocol.hpp:186`–`190`,
  `Hardware.cpp:386`–`420`, DP §4.11); the firmware keeps the setting in RAM and applies it at its next reference update (FW `App.cpp:138`–`145`).
- **Detector**: the device computes it per point (FW `SpectrumAnalyzer.cpp:390`–`442`: positive peak, negative peak, sample of the first half of the
  bin, average over the bin, and `normal` = positive peak on odd bins and negative peak on even bins — Rosenfell). The plugin only selects it
  (`detector`, schema §4); its `tag_value`s are unchanged.
- **Averaging** is the plugin's, over the device's automatically repeated sweeps, exactly as the GUI's `Averaging` does it (GUI `averaging.cpp:102`–
  `177`): a moving mean of `average_count` passes per point — the mean of the complex S-parameters in the network analyzer mode, the mean of the
  linear levels in the analyzer mode — and one frame carries the mean of its cycle's `average_count` passes. The GUI's `Averaging` can take a median
  instead, chosen by a user preference (GUI `spectrumanalyzer.cpp:323`–`326`, `vna.cpp:657`–`660`); the plugin takes the mean, the GUI's behaviour with
  that preference off. The GUI stops the device after the
  configured number of averages in single sweep mode (GUI `vna.cpp:987`, `spectrumanalyzer.cpp:526`); the plugin's cycle ends the same way (`SetIdle`
  after the last pass) and the next cycle averages fresh passes. The GUI's continuous sliding window across sweeps is not reproduced: every frame is
  the mean of its own cycle, which is what the GUI shows in single mode and what `trace[1].average_count` means in the schema.
- **Trace mode** (analyzer, `trace[1].mode`) is the plugin's, as the GUI's trace does it (GUI `trace.cpp:104`–`135`): `max_hold` keeps the larger
  linear level per point, `min_hold` the smaller, across cycles; `clear_write` overwrites. In the analyzer the hold applies to `trace[1]` only — `trace[2]` is always
  written fresh (§4). The hold persists until a `shapes_data` write resets it
  (the GUI's `ResetLiveTraces`, GUI `spectrumanalyzer.cpp:941`); the dBm conversion follows the hold, so holding in linear or in dB gives the same
  trace. In the network analyzer mode `trace[1].mode` holds every
  S-parameter channel by magnitude, the held value keeping its phase; the hold is on the raw values, before the server's calibration.
- **Zero span**: native, §2d — the device's µs timestamps are the axis.
- **Frequencies**: the device computes them per point (linear interpolation, log when the log bit is set — `sweep.spacing`, §2e; the analyzer's are
  always linear; FW `VNA.cpp:59`–`76`, `SpectrumAnalyzer.cpp:59`, `:458`); the plugin reads them from the packets, so a log sweep's frame carries the
  device's own log-spaced list as its `x` (§2d).
- **Status**: the device computes the flags (FW `Hardware.cpp getDeviceStatus`); the plugin maps them like the GUI's flags (GUI `librevnadriver.cpp:305`–
  `358`): `status.pll_unlocked` = source or LO1 not locked, `status.level_error` = unlevel, `status.adc_overload` = ADC overload.

## 2f. Packets per open, per write and per frame

| | Count |
| --- | --- |
| Per open | 2 command packets (`RequestDeviceInfo`, `RequestDeviceStatus`), the `Ack`s and the two data packets, then the 100 ms observation (0 packets sent) |
| Per write | `SetIdle` when the device runs and a `shapes_data` entry follows (1), `SetIdle` for a `mode` entry (1), one `Generator` packet for generator-mode entries (1), one `Reference` packet for `clock.source`/`reference.output` entries (1) — a settings entry sends nothing: the copies carry it into the next settings packet, and the read-back is the copies (§2c) |
| Per frame (analyzer and network analyzer, and the armed single sweep) | the settings packet (1), `SetIdle` at the cycle end (1), the points and status packets arrive on their own; a cycle that had to stop a running device adds its `SetIdle` (1) |
| Per read | `RequestDeviceStatus` (1) for `status.*`, `temperature.*` and `read({})`; `RequestSourceCal` and `RequestReceiverCal` (2, then one answer packet per table point, up to 64 each) and `RequestFrequencyCorrection` (1) for their ids and for `read({})`; none otherwise |
| Per status poll | none — the device sends `DeviceStatus` on its own (§2) |

## 3. Quirks

- **Maximum input level.** `max_input_level` is +10 dBm on every port (LibreVNA user manual, 2022-10: "do not apply a signal with more than +10 dBm"); the
  ports have no input protection. The parameter is read-only and carried in every mode.
- **The device reports no settings and no mode.** Every value the web UI shows besides the status comes from the plugin's copy of what it sent;
  `mode` is the mode of the last settings packet (or the observation at open), `sweeping` the plugin's run flag. The interface is claimed exclusively
  (§2), so a settings packet from another program can only come from a session that claimed the device after this one closed it — and that session's
  datapoints are dropped at the next cycle start (§2d).
- **DP v13 disagrees with the firmware at the same tag.** The bitmap drawings for the SweepSettings configuration (`SO`, `SM`, `SP`, `FP`, `LOG`,
  `syncMode` in another bit order), the stages word and the Generator configuration byte do not match the firmware structs (DP §4.1, §4.11 vs FW
  `Protocol.hpp:155`–`184`, `:192`–`198`); the DP misses `dwell_time` (SweepSettings) and `limits_maxDwellTime` (DeviceInfo); DP says
  `ProtocolVersion` is 13 while the v1.6.5 firmware reports 14. The firmware source is the authority (§2); the version check makes a stale device fail
  loudly instead of misreading fields. The DP's VNADatapoint example table (bitmasks `0x01`, `0x02`, `0x13`, …) matches the firmware; only its bit
  drawing does not.
- **`VNADatapoint` has no CRC** (§2). A cut stream can misframe one; the header scan and the length check resynchronise, and the plugin discards
  input at every cycle start.
- **The device loops its sweeps.** A settings packet without the standby bit starts a sweep that repeats on its own until `SetIdle` (FW
  `App.cpp:329`–`334` restarts the last
  measurement packet on the 1 s hardware timeout; `VNA::Work` and `SA::Work` start the next pass directly). `acquire`'s cycle counts passes itself;
  there is no "sweep finished" packet. A settings packet with the standby bit configures and waits; `InitiateSweep` runs one sweep of it and the
  device waits again, and the 1 s hardware timeout does not fire while it waits (FW `Hardware.cpp:318`–`334`).
- **`InitiateSweep` after `SetIdle` is answered with an `Ack` and no sweep**: the firmware checks the standby mode of the last settings packet but not
  the wait flag when it answers (FW `App.cpp:186`–`195`, `VNA.cpp:334`–`341`). The plugin never sends the packet — the standby flow is not adopted (§2d).
- **The firmware's dwell clamp is dead code**: `VNA::Setup` clamps `settings.dwell_time` and `settings.points` on the previous packet's values and
  only then copies the new ones over (FW `VNA.cpp:159`–`165`), so the device takes what the packet carries; the plugin clamps `dwell_time` to
  `limits_maxDwellTime` and the points to `limits_maxPoints` itself (§2a).
- **The GUI's defaults the plugin replicates**: signal ID on (GUI `librevnausbdriver.cpp:29`) and the DFT speed-up under its 3 kHz RBW
  limit, tracking generator off (GUI `librevnausbdriver.cpp:32`–`33`, `librevnadriver.cpp:568`–`571`), suppress peaks on and the derived fixed power
  (GUI `librevnausbdriver.cpp:30`–`31`, `librevnadriver.cpp:512`–`513`). Signal ID and DFT change what the device measures near images and at low RBW;
  §6 compared the two implementations with signal ID on in both (2026-12-15: the +9.15 dB floor offset closed, +0.31 dB inside the two sweeps' noise)
  and `ALibreVnaSignalIdMovesTheImageLines` measures the bit under the tracking stimulus; the DFT effect below 3 kHz RBW stays unmeasured (§7 L4).
- **The analyzer's point count**: the GUI asks for `span + 1` points below a 1001 Hz span and 1001 at spans of 1001 Hz and above — zero span asks for
  1001 as well (GUI `librevnadriver.cpp:556`–`561`); the
  schema carries the count as `sweep.points` (default 1001). The device bins its samples into the `pointNum` the packet carries (FW
  `SpectrumAnalyzer.cpp:262`–`266`): with more requested points than the span's samples the bins hold one sample each and the trace is oversampled,
  not wrong.
- **Analyzer sweep time.** The device takes `2·span/RBW` samples a sweep, rounded up to a multiple of `pointNum` (FW `SpectrumAnalyzer.cpp:250`–`266`),
  so at least one a point, and six to eight times that with signal ID. Measured at 1001 points with `rbw.auto`: 100 MHz span 9 s (1.1 s with signal ID
  off), 20 MHz 4.5 s, 2 MHz 5.4 s, 10 kHz 1.9 s; several GHz takes minutes. The GUI's settings cost the same: 100 MHz at 10 kHz RBW is about 110 s.
- **The device rounds the RBW**: it picks a sample count that is a multiple of 16 and caps it, so the real RBW differs slightly from the requested one
  (FW `SpectrumAnalyzer.cpp:250`–`259`); the levels belong to the real RBW. The GUI never shows the real RBW either; the plugin reports the requested
  value (the schema's `rbw`).
- **Levels can be extremely negative**: with no signal at a point the detector's float is near zero and `20·log10` reaches −700 dBm; the GUI plots it
  the same way. Not an error, not clamped.
- **−40 dBm is the device's minimum stimulus level** (`limits_cdbm_min`, FW `Hardware.hpp:84`) and the level the GUI session of 2026-12-12 held; a
  fresh GUI's startup default is −10 dBm (GUI `preferences.h:266`, applied at `vna.cpp:669`). The copies start at −40 (the plugin's default, the
  stricter of the two) and a test writes the level it needs (§5).
- **Unplugging during a sweep** is `Code::disconnected` from the link (`LIBUSB_ERROR_NO_DEVICE`), like every other plugin's lost device; a cycle
  whose device stays silent for `stall_limit` is abandoned with `Code::timeout` (§2d).

## 4. Schema

The ids, kinds, units, tags and streams follow the device model §5 spellings; the table marks what the native driver changes.

The groups place what no tag places in the web UI: `bandwidth` (`dft_window`, `dft_mode`), `amplitude` (`max_input_level`,
`apply_receiver_correction`), `sweep` (`sweep.spacing`, `sweep.type`, `sweep.stimulus_frequency`, `sweep.power_start`, `sweep.power_stop`,
`sweep.fixed_power`, `sweep.suppress_peaks`, `dwell_time`, `signal_id`, `s_parameters.select`, `acquisition.limit`), `generator`
(`generator.offset`, `generator.port`, `apply_source_correction`), `status` (`sweeping`, `firmware`, `hardware`, `status.*`, `temperature.*`),
`reference` (`clock.source`, `reference.output`, `frequency.correction`) and `calibration` (the two tables, `calibration.active`). A schema declares
the groups its mode uses.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Set by (packet field) |
| --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `network_analyzer`, `generator` | rw | yes | `device.mode` | the settings packet of the mode; `SetIdle` on the switch |
| `sweeping` | boolean | the acquisition runs; the stimulus is on while a sweep runs | r | no | | plugin's run flag (§2c) |
| `firmware`, `hardware` | text | e.g. `1.6.5`, `1 Rev.B` | r | no | | `DeviceInfo` at open |
| `status.pll_unlocked`, `status.level_error` | boolean | | r | no | | `DeviceStatus` bits (§2e) |
| `status.adc_overload` | boolean | | r | no | | `DeviceStatus` bit (also the frame's `overload`) |
| `max_input_level` | real, dBm | 10 (§3) | r | no | `device.max_input_level` | a constant |
| `temperature.source`, `temperature.lo`, `temperature.cpu` | real, °C | labels Source temperature, LO temperature, CPU temperature | r | no | | `DeviceStatus` (hardware 1 carries them; §2e) |
| `clock.source` | choice | `internal`, `external`, `auto` — the shared id of device model §5 (the FSH, the RSA and the SDRs carry it) | rw | yes | | the `Reference` packet's input bits (§2c, §2e) |
| `reference.output` | choice | `0`, `10`, `100` — MHz, `0` disables the output; the labels Off, 10 MHz, 100 MHz | rw | yes | | `Reference.ExtRefOuputFreq` |
| `frequency.correction` | real, ppm | the stored TCXO correction, monostate until a read fetches it | r | no | | `RequestFrequencyCorrection` → `FrequencyCorrection` (§2c) |
| `calibration.source`, `calibration.receiver` | table | the stored amplitude tables: the columns `frequency` (Hz), `port1`, `port2` (dB); monostate until a read fetches them | r | no | | `RequestSourceCal` / `RequestReceiverCal` → one point packet each (§2c) |
| **network analyzer** | | | | | | |
| `sweep.start`, `sweep.stop` | real, Hz | `MINF` to `MAXF` | rw | yes | `spectrum.start`, `spectrum.stop` | `SweepSettings.f_start/f_stop` |
| `sweep.center`, `sweep.span` | real, Hz | span 0 to `MAXF − MINF` | rw | yes | `spectrum.center`, `spectrum.span` | derived from start and stop |
| `sweep.points` | integer | 2 to `MAXP` | rw | yes | `spectrum.points` | `SweepSettings.points` |
| `if_bandwidth` | real, Hz, log scale | `MINIFBW` to `MAXIFBW` | rw | yes | `vna.if_bandwidth` | `SweepSettings.if_bandwidth` |
| `trace[1].average_count` | integer | 1 and up; the plugin's passes per frame (§2e) | rw | yes | `spectrum.average_count` | copy only (the device does not average) |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced; the stimulus, on during a sweep; inert while `sweep.type` is `power` | rw | yes | `generator.level` | `SweepSettings.cdbm_excitation_start/stop` |
| `s_parameters.select` | choice | `forward` (s11, s21), `full` (all four), `reverse` (s12, s22) | rw | yes | `vna.parameters` | the excited ports and stages of `SweepSettings` |
| `calibration.active` | text | `None` always: the plugin applies no error correction (the server does, and then sets the label), and the network analyzer frame says `uncalibrated` | r | yes | `vna.calibration` | — |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` (§2d) |
| `acquisition.limit` | integer | 0 to 65535, coerced; 0 (the default) is unlimited: the number of frames the plugin delivers before it stops a continuous run (§2d) | rw | no | | copy only |
| stream `s_parameters` | `s11`, `s21`, `s12`, `s22`: complex, linear, vs Hz (vs dBm in a power sweep, §2d) | the plugin's computation (§2e) | | | | settings packet, datapoints |
| `dwell_time` | real, s, default 0 (the GUI's startup value, GUI `preferences.h:273`) | 0 to `limits_maxDwellTime` (10239 µs), coerced; the settling time the device holds at every point | rw | yes | | `SweepSettings.dwell_time` (§2e) |
| `sweep.spacing` | choice | `linear` (the default), `log` | rw | yes | | the `SweepSettings` log bit (§2e) |
| `sweep.type` | choice | `frequency` (the default), `power` — the S-parameters against the stimulus power; the frame's `x` is dBm (§2d) | rw | yes | | `SweepSettings` f_start/f_stop and power fields (§2e) |
| `sweep.stimulus_frequency` | real, Hz | `MINF` to `MAXF`, coerced; the fixed stimulus frequency of a power sweep (the GUI's `VNA:STIM:FREQ`, "at:"); inert while `sweep.type` is `frequency`; the default is the GUI's startup 1 GHz (GUI `preferences.h:269`) | rw | yes | | `SweepSettings.f_start/f_stop` in a power sweep |
| `sweep.power_start`, `sweep.power_stop` | real, dBm | `MINPOW` to `MAXPOW`, coerced; the power sweep's endpoints (the GUI's `VNA:POW:START/STOP`); inert while `sweep.type` is `frequency`; the defaults are the GUI's startup −30 and −10 dBm (GUI `preferences.h:267`–`268`) | rw | yes | | `SweepSettings.cdbm_excitation_start/stop` in a power sweep |
| `sweep.fixed_power` | boolean, default true | the attenuator and source power stay across the sweep; the device adapts them per point when it is off or the two excitation levels differ (§2e) | rw | yes | | the `SweepSettings` fixed power bit |
| `sweep.suppress_peaks` | boolean, default true | the device shifts the PLL references and the 2.LO to keep integer spurs and LO shifts out of the sweep (§2e) | rw | yes | | the `SweepSettings` suppress peaks bit |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `min_hold`; every S-parameter channel, by magnitude (§2e) | rw | yes | `spectrum.trace_mode` | copy only (the plugin holds) |
| calibration with standards | | | | | | the server computes it from the raw data ([protocol](../protocol.md#calibration)) |
| de-embedding | | | | | | the server computes it from the raw data (a future step) |
| **analyzer** | | | | | | |
| `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` | real, Hz | `MINF` to `MAXF`; span 0 to `MAXF − MINF`; span 0 is the native zero span (§2d) | rw | yes | `spectrum.start`…`span` | `SpectrumAnalyzerSettings.f_start/f_stop` |
| `sweep.points` | integer | 2 to `MAXP`, coerced; the count the device bins its samples into (§3), the default the GUI asks for at spans of 1 kHz and above | rw | yes | `spectrum.points` | `SpectrumAnalyzerSettings.pointNum` |
| `rbw` | real, Hz, log scale | `MINRBW` to `MAXRBW`; the device rounds it (§3); a write turns `rbw.auto` off | rw | yes | `spectrum.rbw` | `SpectrumAnalyzerSettings.RBW` |
| `rbw.auto` | boolean, default true | `rbw` follows the span (§2c) | rw | yes | `auto_of` `rbw` | copy only |
| `detector` | choice | `peak`, `neg_peak`, `normal`, `sample`, `average` (`tag_value` `vendor:average`) | rw | yes | `spectrum.detector` | the configuration bits (device computes, §2e) |
| `dft_window` | choice | `none`, `kaiser`, `hann`, `flattop` | rw | yes | | the configuration bits |
| `signal_id` | boolean, default true (the GUI's default) | image rejection: the device samples every point with six to eight LO and prescaler combinations and keeps the smallest level per bin (§2e) | rw | yes | | the configuration bit 2 |
| `dft_mode` | boolean, default true (the GUI's setting) | the DFT speed-up: the device computes the RBW in the FPGA when the tracking generator is off, the span is not zero and the RBW is at most 3 kHz (§2e) | rw | yes | | the configuration bit 6, derived as the GUI derives it |
| `apply_receiver_correction` | boolean, default true (the GUI's) | the device multiplies the reported levels by its stored receiver table (§2e); off, the frame says `uncalibrated` | rw | yes | | the configuration bit 7 (`ARC`) |
| `apply_source_correction` | boolean, default false (the GUI's) | the device adds its stored source table to the tracking generator's level (§2e) | rw | yes | | the configuration bit 9 (`ASC`) |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `min_hold` | rw | yes | `spectrum.trace_mode` | copy only (the plugin holds, §2e) |
| `trace[1].average_count` | integer | 1 and up | rw | yes | `spectrum.average_count` | copy only |
| `trace[2].enabled` | boolean, default false | the channel `trace[2]` of the stream: the port 2 level of the same results, written fresh (the plugin's hold modes apply to `trace[1]` only, §2e); a write is a schema change (sim.md §4) | rw | yes | `spectrum.trace_enabled` (device model §5 Device traces) | copy only (the device reports port 2 in every result) |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` |
| `acquisition.limit` | integer | as in the network analyzer section | rw | no | | copy only |
| stream `spectrum` | `trace[1]` and, with `trace[2].enabled`, `trace[2]` in dBm vs Hz (vs s in zero span) | the port levels, `ARC` applied by the device when it is on (§2e) | | | | settings packet, results |
| `generator.output` | boolean | the tracking generator is on while an analyzer sweep runs | rw | yes | `generator.output` | the configuration bit |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `trackingPower` |
| `generator.offset` | real, Hz | −`MAXF` to `MAXF`, coerced | rw | yes | | `trackingGeneratorOffset` |
| `generator.port` | choice | `port1`, `port2` | rw | yes | | the configuration bits (minus one) |
| tracking generator normalization | | store the reference sweep in a memory slot (`measure.store`) and set `memory_math` to that slot — data − memory in dB is the GUI's normalisation at its default level; the GUI's `SA:TRACKing:NORMalize:LVL` target level has no layer-2 counterpart (measurement.md#trace-math) | | | | |
| **generator** | | | | | | |
| `generator.frequency` | real, Hz | `MINF` to `MAXF` | rw | yes | `generator.frequency` | `Generator.frequency` |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `Generator.cdBmLevel` |
| `generator.port` | choice | `port1`, `port2`; kept while the output is off | rw | yes | | the configuration bits |
| `generator.output` | boolean | the output is on until the next packet or `SetIdle` (§2b, §2c) | rw | yes | `generator.output` | the configuration bits (0 = off) |

Not offered: `ref_level`, `display.range`, `attenuation`, `preamp`, `sweep_time`, `unit.power` — the LibreVNA has none of them.

`calibration.active` keeps its text kind (the schema is unchanged) and reads `None` always: no error correction is active, and the network analyzer
frames carry `uncalibrated` true (§2d).

## 5. Safety and tests

### Safety and the never-send list ([bench rules](../development/hardware_bench.md))

- **The never-send list**: the firmware update packets `ClearFlash` (8), `FirmwarePacket` (6), `PerformFirmwareUpdate` (9); the writes of
  the stored calibration and correction tables — `SourceCalPoint` (18), `ReceiverCalPoint` (19), `FrequencyCorrection` (22) in the host-to-device
  direction; and `ManualControl` (4), the manual hardware control. `is_never_sent(PacketType)` implements it; every send passes the guard, a match is
  `Error{Code::device_error}` (`refusing to send <name>: it is on the never-send list`) and nothing goes on the wire. The unit tests check the list in
  both directions and scan every packet the plugin can build (§5 Unit tests). The device's tables are only ever read by the firmware itself (the
  `ARC`/`AC` bits, §2e); the plugin never writes them.
- **The plugin limits nothing beyond the device.** Levels range over the device's own limits (§2a); the generator, the tracking generator and the
  stimulus can be switched on; a write is sent as the user asks.
- **Bench facts.** Port 1 goes through a 3 dB attenuator to port 2 (`librevna_thru`); the generator and either port's stimulus are allowed.
- **Level rules of the tests (not of the plugin).** A hardware test writes port 1 at −20 dBm or below (the agent rule of
  [bench rules](../development/hardware_bench.md) 2–3, like the other generators; port 2 then sees at most −23 dBm; rule 1: at most −10 dBm) — the
  tests and the standard writes below stay at −30 dBm, which the rule allows —, switches its outputs off at
  the end (the fixture's teardown, also on failure) and needs no other device. A test never
  assumes a configuration: it writes the state it needs first.
- Open and close change nothing on the device (§2b): close sends nothing, so a test that leaves an output on must switch it off in its teardown — the
  fixture does (`generator.output` false where the mode has it, which sends the `Generator` packet with port 0).
- The LibreCAL (`1209:4122`) is never touched: discovery never lists it, the plugin opens no serial port.
- Every hardware test has a CTest `TIMEOUT`.
- Windows: the device needs a WinUSB driver; libusb is built from source and the path is not run against a device.

### Unit tests (suite `LibreVna`, `rfbench_ut_librevna`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/librevna/` with `src/` (`address.cpp`, `packet.cpp`, `link.cpp`, `librevna_device.cpp`,
  `settings.cpp`, `compute.cpp`, `schema.cpp`, `window.cpp`, `read_write.cpp`, `acquire.cpp`, `driver.cpp`, `plugin.cpp`),
  `src/include/rfbench/plugins/librevna/` (`librevna_device.hpp`, `librevna_protocol.hpp`), `src/include_private/` — flat, as in tinysa and sim —
  (`librevna_internal.hpp`, `link.hpp`, `compute.hpp`), `tests/`
  (`ut_pure.cpp`, `ut_compute.cpp`, `ut_open.cpp`, `ut_write.cpp`, `ut_acquire.cpp`, `ut_replay.cpp`, `fake_device.hpp`, `test_support.hpp`,
  `conformance.cpp` — the suite of the SDK, label `conformance`), `tests/data/`, and `fuzz/` (the locator and the packet decoder).
- **Scripted device.** `fake_device.hpp` is a stateful stand-in for the LibreVNA, scripted from this document, not recorded: it keeps the settings the
  plugin sent, answers the requests with `Ack`/`DeviceInfo`/`DeviceStatus` packets, and generates `VNADatapoint`/`SpectrumAnalyzerResult` packets for
  the sweeps it is told to run. It implements `PacketLink`, logs every packet it receives and flags a packet type it does not list or that is on the
  never-send list. Its `ut_*.cpp` tests carry that remark in their top comment.
- **Recordings.** `tests/data/ALibreVna<HardwareTest>.jsonl` is a copy of the file the hardware test recorded. The format is the jsonl of §2's
  recorder: a header line `{"rfbench_packet_recording":1}`, then one line per packet, `{"t":<seconds since the start>,"dir":"tx"|"rx","hex":<the
  packet bytes>}`, and `"eof"`/`"error"` lines for a link that is gone or a failing call, whose message is under `"data"` (replay also takes a `"quiet"`
  line, one receive without a packet) — the shape of `transport::record`, but per packet: `transport::record` wraps a
  `Stream`, whose reads are delimited by a separator the binary protocol does not have. Replay is strict: a send that differs from the recording's next
  `tx` fails the test. `NoLibreVnaRecordingContainsAnUnlistedPacket` feeds every `tx` packet of every recording to the guard and the replay list;
  `ARecordedPacketDecodesToItsDocumentFields` decodes every `rx` packet to the document's fields (an rx table or correction packet is the device's
  answer to a read, so the never-send guard covers the `tx` lines only). `ut_replay.cpp` replays the
  open and the mode switches of the bench through `ReplayLink`. The recordings that exercise `read({})` or a settings write carry the current read
  traffic (the read fetches the status, both tables and the frequency correction) and the new write fields; the replay tests follow them.
- Tests: the locator (`ALibreVnaLocatorParsesTheSerialForm`, `ALibreVnaLocatorRefusesEveryFaultyPartAndNamesIt` — a locator with a `:` among them);
  `ACrcMatchesTheZlibCrc32` and `APacketRoundTripsThroughEncodeAndDecode` and `ADecodeFollowsTheFirmwareRules` (garbage before the header, a short
  length, a CRC mismatch, a datapoint with a zero CRC) against the protocol document's field tables and the bench recordings
  (`ARecordedPacketDecodesToItsDocumentFields`); `TheNeverSendListIsRefusedInEveryPacketType` and `EveryPacketThePluginCanBuildPassesTheGuard` (the
  scan: every builder — the settings, generator, request and idle packets — is called with edge values and its type checked against the guard);
  discovery (`ALibreVnaDiscoversUsbAndConfiguredAddresses`, `ALibreVnaListsNoDeviceWithoutASerial`, the LibreCAL is never listed);
  `TheLibreVnaModuleLoads`; open (the two command packets and nothing else, `ALibreVnaOpenSendsNothingThatChangesState`; the version check
  `ALibreVnaRefusesADeviceWithAnotherProtocolVersion`; refusals `busy`, `disconnected`, `unsupported`; a cancelled open; the observation sets mode and
  `sweeping`; the schema per mode; close sends nothing); the computations (`ut_compute.cpp`: `ASParametersComeOutOfTheReceiverValuesAsTheGuiComputesThem`
  — hand-computed ratios from crafted datapoint bytes, both stage layouts; `ASaLevelsAreDbmOfTheLinearLevel`; `AAveragingMeansThePasses`;
  `ATraceModeHoldsMaxAndMinAcrossCyclesAndClearsOnWrite`; `AZeroSpanAxisCarriesTheDeviceTimes`); write (the window as before, request order, collapse, coercions, the refusals, the mode switch and
  `schema_changed`, the generator packet with all four values, the tracking generator, `s_parameters.select` and the channels, `continuous` sends
  nothing, a shapes_data write drops the pending cycle with `SetIdle`); read; run; acquire (one cycle in each mode, `average_count` passes per frame,
  single sweep arms one cycle, continuous delivers frame after frame, pause keeps the cycle pending, idle stops, the stall times out, a status packet
  reports `changed`, missing points make `complete` false, the generator mode delivers no frames, the progress reports, zero span delivers the time
  axis). The lost packets and short payloads: `ACommandWhoseAckIsDroppedIsSentOnceMore`, `ARequestWhoseDataPacketIsDroppedIsSentOnceMore`,
  `ALibreVnaDatapointsDuringAReadJoinThePendingCycle`, `AShortDeviceInfoPayloadIsAnErrorNotAThrow`; the recorder's error line:
  `ARecordedErrorLineCarriesItsMessageUnderData`.
- **Extended-settings tests.** Encoding (`ut_write.cpp`, `ut_pure.cpp`): the builders place the bits the firmware lays out — including the standby bit the device
  never sets (§2d) — the log bit from `sweep.spacing`, `dwell_time` coerced to `limits_maxDwellTime`, the fixed power bit from the GUI's derivation and
  the suppress peaks bit; the power sweep sends the stimulus frequency as both edges and `sweep.power_start/stop` as `cdbm_excitation_start/stop`; the
  `SpectrumAnalyzerSettings` packet carries the signal ID bit, the DFT bit derived as the GUI derives it, `ARC` from `apply_receiver_correction` and
  `ASC` from `apply_source_correction`; one `Reference` packet per reference write with the output frequency in Hz (0 disables it) and the two input
  bits; the analyzer `sweep.points` goes into `pointNum` and is accepted. The derived bits on the wire (`ut_write.cpp`,
  `ADerivedBitsGoOutAsTheGuiDerivesThem`): the dwell time rides the settings packet, the fixed power bit follows the parameter and the two excitation
  levels' equality, and the signal ID, ARC and ASC bits follow their copies; the DFT bit goes out only with the tracking generator off, a non-zero span
  and the RBW at most 3 kHz. Read-back (`ut_write.cpp`): `read({})` and the ids `temperature.*`,
  `frequency.correction`, `calibration.source` and `calibration.receiver` send their request packets and collect the answers — one point packet per
  table point (the first naming `totalPoints`), the frequency correction a float ppm; the fake device's table and status answers decode to the
  documented fields. Frames (`ut_compute.cpp`, `ut_acquire.cpp`): the power sweep's `x` is dBm from the per-point excitation (a `Grid` when the points
  are uniform within 0.02 dB, points otherwise); the log sweep's `x` carries the device's per-point frequencies; `trace[2]` appears with
  `trace[2].enabled` and carries port 2. Acquisition limit (`ut_acquire.cpp`): a continuous run delivers `acquisition.limit` frames and then stops;
  the count starts over on a write of the limit or `continuous`, a mode switch and an arm. The armed single sweep (`ut_acquire.cpp`,
  `ALibreVnaSingleSweepDeliversOneFrame`): the cycle runs on the normal flow — no standby bit, no `InitiateSweep`, `SetIdle` at the cycle end (§2d).
  Never-send (`ut_pure.cpp`): the scan covers `Reference` (not on the list — the firmware stores nothing from it, FW
  `Hardware.cpp:378`–`429`) and the three read requests; `SourceCalPoint`, `ReceiverCalPoint` and `FrequencyCorrection` are still
  refused in the write direction.

### Hardware tests (suite `LibreVnaHardware`, `rfbench_hw_librevna`)

- Two tiers. **Basic** (label `hardware`, `TIMEOUT 180`; the runner test also `hw_long`): communication and the plugin's own behaviour, no
  assertion about what is cabled to the RF ports; a sweep's own stimulus is on while it runs at the level the test writes (port 1 at −20 dBm or below,
  the agent level rule of [bench rules](../development/hardware_bench.md) 2–3; the tests and the standard writes stay at −30 dBm), and the generator test additionally switches the
  generator output on (Bench facts above).
  **Advanced** (label `hardware_rf`): skip unless `RFBENCH_RF_SETUP` names `librevna_thru` (fitted, §1). Three `gtest_discover_tests` calls in `plugins/librevna/CMakeLists.txt` as before.
  Every test skips unless `RFBENCH_HARDWARE=1` and `discover` lists a `librevna:` address, with a message naming what is missing; recordings go to
  `$RFBENCH_RECORD_DIR/<test>.jsonl` when set. No test needs another device open at once.
- **Test rules, not plugin rules.** A test never assumes a configuration: it writes the state it needs first. Port 1 stays at −20 dBm or below (the
  agent level rule of bench rules 2–3). The
  fixture's teardown writes `generator.output` false where the mode has it, lets the device settle (so a stimulus that is still on is off by the time
  the test ends) and destroys the device.
- **Standard network analyzer write**: `mode` `network_analyzer`, `sweep.start` 400 MHz, `sweep.stop` 500 MHz, `sweep.points` 101, `if_bandwidth`
  10 kHz, `trace[1].average_count` 1, `generator.level` −30 dBm. **Standard analyzer write**: `mode` `analyzer`, `sweep.center` 433.92 MHz,
  `sweep.span` 2 MHz, `rbw` 100 kHz, `detector` `peak`, `trace[1].average_count` 1.

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `ALibreVnaIsDiscoveredAndOpens` | basic | `discover`: one entry for the serial; `Driver::open` in < 15 s (logged); the label starts `LibreVNA `; `read({})` has every readable id; then close and re-open: the same values, open < 15 s again |
| `ALibreVnaSweepsTheAnalyzerOnce` | basic | standard analyzer write; one frame: 1001 finite levels, `x` equals the window; `sweeping` false after `idle`; duration logged |
| `ALibreVnaDefaultAnalyzerShowsATraceWithinTwoSeconds` | basic | `mode` `analyzer` alone on a fresh open: the first (partial) frame in < 2 s, the complete sweep in < 15 s with finite levels |
| `ALibreVnaSweepsTheNetworkAnalyzerOnce` | basic | standard network analyzer write; one frame: channels `s11`, `s21`, 101 finite complex points each, `x` equals the window, `uncalibrated`; `sweeping` false after `idle`; duration logged |
| `ALibreVnaReadsBackAndCoercesEverySetting` | basic | IF bandwidth 0.001 Hz, 1 point and −90 dBm are `coerced`; window start above stop; RBW 1 Hz `coerced`; detector, trace mode and RBW read back |
| `ALibreVnaSwitchesModes` | basic | analyzer → network analyzer → analyzer → generator → analyzer; each mode reads back and the schema has the mode's ids; the generator output reads false after the switch back |
| `ALibreVnaWritesBackTheS12AndS22Traces` | basic | `s_parameters.select` `full`: four channels, one frame; `forward`: two |
| `ALibreVnaReverseSweepTakesHalfTheTimeOfTheFullOne` | basic | a reverse sweep takes a forward one's time, under 0.7 of a full one's, and reads port 2 as the full one does |
| `ALibreVnaDrivesTheGeneratorAndLeavesItOff` | basic | generator mode: frequency 433.92 MHz, level −30 dBm, port 2, output on; read back; output off; after close and re-open the output reads false (the copy) |
| `ALibreVnaCloseDuringASweepReturnsWithin200Ms` | basic | analyzer, RBW 13 Hz at 2 MHz span, `acquire` on a thread; 2 s in, a `close` request: `acquire` returns within 200 ms, the destructor within 200 ms |
| `ALibreVnaRunsInARunnerForSixtySeconds` (`hw_long`) | basic | network analyzer, standard write, a `DeviceRunner`: ≥ 1 frame within 15 s; a `write` of `if_bandwidth` 20 kHz during acquisition delivers its values; at 30 s `continuous` false: no frame until 55 s; sequences non-decreasing; never `unresponsive` |
| `ALibreVnaWritesBackEveryNewSetting` | basic | writes each extended setting (`sweep.spacing`, `sweep.type`, `sweep.stimulus_frequency`, `sweep.power_start/stop`, `sweep.fixed_power`, `sweep.suppress_peaks`, `dwell_time`, `acquisition.limit`, `signal_id`, `dft_mode`, `apply_receiver_correction`, `apply_source_correction`, `clock.source`, `reference.output`, `trace[2].enabled`, the analyzer `sweep.points`); each reads back its value (the read-back is the copy, §2c); every written value goes back to its default and the standard writes restore the state |
| `ALibreVnaSweepsLogAndPowerAndPort2` | basic | log sweep: one frame, `x` is the device's log-spaced frequencies (not a `Grid`); power sweep (`sweep.type` `power`, stimulus 1 GHz, −30…−20 dBm): one frame, `x` in dBm across the endpoints; `trace[2].enabled` true: the `spectrum` stream carries the `trace[2]` channel with finite levels |
| `ALibreVnaReadsTemperaturesAndCorrectionAndTables` | basic | `temperature.source/lo/cpu` are finite °C in a plausible range; `frequency.correction` is a finite ppm; `calibration.source` and `calibration.receiver` hold at least one point (the firmware's default table: 1 GHz, 0 corrections); `read({})` carries all of them |
| `ALibreVnaArmsSingleSweeps` | basic | standard network analyzer write; `run("single_sweep")` × 5 on the normal flow, the median duration logged; the baseline is the single-sweep duration `ALibreVnaSweepsTheNetworkAnalyzerOnce` logs in the same bench run (L2); the standby flow is not adopted (§2d, measured 2026-12-14) |
| `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` | `hardware_rf`, `librevna_thru` | standard network analyzer write; the median of \|S21\| in dB is above −15 dB; skips unless `RFBENCH_RF_SETUP` names the thru (passes on the bench, 2026-12-13) |
| `ALibreVnaPowerSweepOfTheThruStaysFlat` | `hardware_rf`, `librevna_thru` | power sweep at 1 GHz from −40 to −20 dBm (the stimulus endpoints stay at or below −20 dBm, the bench's level rule, §5 above): \|S21\| stays flat over the sweep within a tolerance the run states (the thru is linear; a drift would mean the source or receiver correction is off); the numbers land in §6 |
| `ALibreVnaSignalIdMovesTheImageLines` | `hardware_rf`, `librevna_thru` | analyzer with the tracking generator on at −30 dBm into the thru: signal ID off vs on — the stimulus level (the median of `trace[2]`, the port-2 receiver the stimulus arrives on through the thru) stays the same within a stated tolerance, and the image measure (the trace's median absolute deviation) is stated for both; the numbers land in §6 |

### Recordings made

Recordings copied to `tests/data/`: `ALibreVnaIsDiscoveredAndOpens`, `…SweepsTheAnalyzerOnce`, `…SweepsTheNetworkAnalyzerOnce`,
`…ReadsBackAndCoercesEverySetting`, `…SwitchesModes`, `…WritesBackTheS12AndS22Traces`, `…DrivesTheGeneratorAndLeavesItOff`,
`…CloseDuringASweepReturnsWithin200Ms`, `…WritesBackEveryNewSetting`, `…SweepsLogAndPowerAndPort2`, `…ReadsTemperaturesAndCorrectionAndTables`,
`…ArmsSingleSweeps`, `…RunsInARunnerForSixtySeconds`. `ut_replay.cpp` replays `ALibreVnaIsDiscoveredAndOpens` and `ALibreVnaSwitchesModes`.

## 6. Verification against LibreVNA-GUI

The GUI is run by hand for the comparison only (it and the plugin cannot hold the device at the same time: one closes before the other opens). Same
settings, same device state, one bench run per mode; the numbers land here with the date.

**Bench run of 2026-12-13** (firmware 1.6.5, hardware 1 Rev.B, serial 209D30805532). The GUI (v1.6.5, its SCPI server on port 19542) took the device
first; a PID the run started killed it before the plugin's native USB driver opened it; the plugin's run ended with its outputs off.

*VNA, uncalibrated S11/S21 at the standard write* (400–500 MHz, 101 points, IF bandwidth 10 kHz, stimulus −30 dBm, average 1). Band means of the
magnitudes, and the per-point complex difference (plugin − GUI) over the 101 points:

| | mean \|S11\| | mean \|S21\| | mean \|ΔS11\| | mean \|ΔS21\| |
| --- | --- | --- | --- | --- |
| GUI | −26.80 dB | −5.16 dB | | |
| plugin | −26.77 dB | −5.19 dB | 0.0008 | 0.0041 |

The two agree to about 0.03 dB in magnitude and to a few thousandths in the complex plane — the sweep-to-sweep noise of one uncalibrated measurement.
The plugin's receiver-value → S-parameter pipeline (§2e) is the GUI's.

*SA levels* (center 433.92 MHz, span 2 MHz, RBW 100 kHz, +peak detector, average 1, port 1; the GUI's RBW, detector, center and span were read back
over SCPI and are identical to the plugin's). No calibration signal is cabled on this bench, so this compares the two noise floors of the same input:

| | mean | peak |
| --- | --- | --- |
| GUI | −95.28 dBm | −85.32 dBm |
| plugin | −86.14 dBm | −77.51 dBm |

The plugin's floor sits about 9.1 dB above the GUI's (per-point difference: mean +9.15 dB, stdev 6.8 dB — the spread is the two sweeps' independent
noise). Everything the two share is verified: RBW, detector, center, span (read back over SCPI), the Kaiser window (the GUI's saved `SAWindow=1`, the
plugin's default — the firmware applies it even in analog mode, FW `SpectrumAnalyzer.cpp:250`–`259`, `:284`), receiver correction (ARC) on in both, and
average 1. The DFT speed-up is not a factor at this RBW: 100 kHz is above the 3 kHz limit, and both ran in analog mode. The one setting that differs is
**signal ID** (§3): the GUI's USB driver holds it on by default (`librevnausbdriver.cpp:29`, and in this bench's saved configuration), and above a 10 kHz
RBW the firmware then samples the ADC at eight prescalers to move the aliased images away from the IF (FW `SpectrumAnalyzer.cpp:294`–`306`); the plugin
ran with signal ID off. A broadband noise floor contains those images, so with signal ID off the plugin's floor keeps the image power the GUI's
moves away — the higher floor, in the direction signal ID predicts. The dBm conversion itself is the same in both — `20·log10` of the device's
receiver-corrected linear level — and it is verified independently by the VNA agreement above and by the §2e unit tests; §7 L4 stays the open row for how
far signal ID moves the levels near an image.

**The signal ID comparison re-run (2026-12-15).** The row above ran with the plugin's signal ID off; `signal_id` is true by default (the
GUI's default, `librevnausbdriver.cpp:27`–`33`). The comparison repeated by hand as this section does — the GUI first (v1.6.5, its SCPI server on port
19542, killed by the PID the run started; the device disconnected before the plugin's native USB driver opened it), then the plugin, one device at a
time; the plugin's run ended with its outputs off. The same SA settings (center 433.92 MHz, span 2 MHz, RBW 100 kHz, +peak, average 1; the GUI's read
back over SCPI and identical to the plugin's), `signal_id` true in the plugin and the GUI's default on:

| | mean | peak |
| --- | --- | --- |
| GUI | −96.20 dBm | −86.08 dBm |
| plugin | −95.89 dBm | −85.99 dBm |

The per-point difference (plugin − GUI, 1001 points): mean **+0.31 dB**, stdev 7.86 dB — the two sweeps' independent noise. **The +9.15 dB offset of the
row above is closed**: with signal ID on the plugin's floor lands 0.31 dB from the GUI's, inside the noise — the firmware's prediction (§2e) held: the
images move away from the bins, and the image power the off floor kept (≈ 9 dB here) leaves it.

`ALibreVnaSignalIdMovesTheImageLines` (hardware_rf, §5) adds the on-vs-off measure with the tracking generator into the thru (2026-12-15): the stimulus
arrives at the port-2 receiver through the thru — the port-1 receiver sees only the return path — and `trace[2]` carries it: median −35.80 dBm with
signal ID off vs −35.77 with it on (0.03 dB, inside the 1.5 dB the run states), and the trace's median absolute deviation 0.02 dB vs 0.01 dB. Under a
full-span tracking stimulus the aliased images fold into the stimulus itself, so no discrete image lines move; the measure that answers the floor
question is the SA one above. L4 narrows to the DFT speed-up below 3 kHz RBW, which stays unmeasured.

**The power sweep of the thru (2026-12-14).** `ALibreVnaPowerSweepOfTheThruStaysFlat`: the uncalibrated \|S21\| of the port-1 → 3 dB → port-2 thru stays
flat over −40…−20 dBm at 1 GHz — median −5.49 dB, peak-to-peak 0.14 dB, inside the 6 dB the run states; the few dB below the pad are the uncalibrated
cable mismatch (§2e applies no correction without a calibration).

## 7. Open questions

Not settled; each is measured by the test named and written into the place named before the code relies on it:

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| L1 | The device reports protocol version 14, firmware 1.6.5 and the limits of §2a on the bench unit | `ALibreVnaIsDiscoveredAndOpens` (logged) | §1, §2 |
| L2 | Sweep times of the native driver (the old GUI-era numbers: 5.25 s for 2 MHz at RBW 100 kHz, 0.77 s for 101 points at 10 kHz) and the packet rate at the highest IF bandwidth | `…SweepsTheAnalyzerOnce`, `…SweepsTheNetworkAnalyzerOnce` (logged) | §2, §3 |
| L3 | The GUI comparison numbers of §6 | the manual runs of §6 | §6 |
| L4 | How far signal ID and the DFT speed-up move the analyzer levels near an image and below 3 kHz RBW — signal ID measured 2026-12-15 (§6): the re-run with it on in both closed the +9.15 dB floor offset (+0.31 dB, inside the two sweeps' noise), and `ALibreVnaSignalIdMovesTheImageLines` shows no discrete image lines move under a full-span tracking stimulus; what remains is the DFT speed-up below 3 kHz RBW, unmeasured | the §6 re-run and the hardware_rf test (both done); a low-RBW measure for the DFT part would need a new row | §3, §6 |
| L5 | The Ethernet transport of DP §2.2 (ports 19544/19545, SSDP discovery) is unimplemented: USB is the one path; if it is ever wanted it needs a new decision | — | §1 |
| L6 | `limits_maxDwellTime` is 10239 µs per the firmware source; `dwell_time` is delivered and reads back on the bench (`ALibreVnaWritesBackEveryNewSetting`), but the value against a slow DUT is unverified — the bench has no slow DUT | — | — |

**A future step: the compound device, the sync and the four stages — a separate step that needs two LibreVNAs.** Design
notes for it, from the firmware at v1.6.5:

- **Sync.** `SweepSettings` carries `syncMaster` (bit 1) and `syncMode` (bits 5–6: 0 none, 1 USB, 2 external reference, 3 trigger — "not supported
  yet by hardware", FW `Protocol.hpp:166`–`173`); `SpectrumAnalyzerSettings` carries the same two fields (bits 12–14). A compound device opens two
  plugins against two serials; the step needs a server-side grouping (two devices, one schema) — a device-model question (one device or several),
  not a plugin one. The plugin keeps `syncMode` 0 and `syncMaster` 0 until then (§2).
- **Stages.** `SweepSettings` carries `stages` and `port1Stage`…`port4Stage` (3 bits each, FW `Protocol.hpp:175`–`179`): which stage of a compound
  device each port belongs to. The bench hardware is 2-port, so compound stages only mean something with two synchronised units; the single-device
  plugin uses the word for the excitation order alone (`0x1240` for `forward`, `0x2441` for `full`, §2e).
- **External trigger.** `SetTrigger` (28) and `ClearTrigger` (29) exist, but the firmware handles them only while the GUI holds the device in USB_GUI
  mode (FW `App.cpp` dispatch: a `Nack` otherwise), so a native trigger in/out needs that decision re-opened; the plugin never sends
  them (§2, §5).
- **What it must not break.** The never-send list, the single-device frames of §2d and the schema ids stay as they are; the compound step adds a
  grouping layer and the sync fields, and changes nothing here.