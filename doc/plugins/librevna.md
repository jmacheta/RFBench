# Plugin `librevna`: LibreVNA over its device protocol on USB

Step Q4: the plugin speaks to the LibreVNA itself, the USB device protocol of the firmware over libusb-1.0. LibreVNA-GUI takes no part at run time or
in tests; the one address is `librevna:<serial>[?record=<file>]`. The schema keeps its ids, kinds, units, tags and streams, so the web UI and its tests
change nothing; what the native protocol adds at no extra cost where [the audit](../audit/librevna.md) marks it Q4 is the device status packets (§2)
and the native zero span (§2d, §2e). Everything the GUI computes — the S-parameters from the receiver values, the dBm levels with the device's
amplitude corrections, the detector, the averaging and the trace modes — the plugin computes itself, exactly as the GUI computes it (§2e, with the GUI
source lines it follows). Calibration stays Q8: the plugin delivers uncalibrated data, the frame says `uncalibrated` and `calibration.active` reads
`None` (§4).

Sources. **FW** = the LibreVNA firmware at tag `v1.6.5` of github.com/jankae/LibreVNA (`Software/VNA_embedded/`), fetched with `gh api` 2026-12-13;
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
  The cabling: port 1 goes through a 3 dB attenuator to port 2 (`librevna_thru`, owner, 2026-12-13 21:50).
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
field is zero and checks no others' absence. Decoding follows the firmware's own rules (FW `Protocol::DecodeBuffer`): bytes before a `0x5A` header
are skipped; a length below 8 (every field but the payload) or above the firmware's bound `sizeof(PacketInfo) × 2` ≈ 522 — its largest union member is
`FirmwarePacket` at 260 bytes — is an error, one byte is skipped and the scan resumes; a CRC mismatch drops one byte and resynchronises. The plugin's
decoder runs the same rules with its own generous length bound of 1024; the largest legitimate packet is a 32-value `VNADatapoint` at 308 bytes.
Encoding is the pure function `encode_packet(type, payload)`; decoding is `PacketDecoder::feed(bytes)` + `next_packet()`, which buffers a partial
packet between calls.

### Protocol version check

`DeviceInfo` carries `ProtocolVersion` at offset 0. The plugin implements **version 14**, the version the `v1.6.5` firmware reports (FW
`Protocol.hpp:13`, `Hardware.hpp:72`). Open reads `DeviceInfo` before anything else and refuses any other version with `Error{Code::unsupported}`
naming the version and the firmware it was written for. DP (v13) is stale against the firmware at the same tag — its bitmaps for the SweepSettings
and Generator configuration bytes and for the VNADatapoint description differ from the firmware structs (§3), and it misses `dwell_time` in
SweepSettings and `limits_maxDwellTime` in DeviceInfo — so the layouts in this document are the firmware's, field for field.

### USB transport

libusb-1.0, added with `find_package(PkgConfig)` + `pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)` in `plugins/librevna/CMakeLists.txt`
(a package one component uses is declared there; libusb has no CMake build of its own, so CPM does not fit); the CI installs `libusb-1.0-0-dev`
(`.github/workflows/ci.yml`). The link opens the device by VID/PID and the serial of the address, claims interface 0 and talks to the bulk endpoints;
a failing claim (another program holds the device) is `Error{Code::busy}`, a device that is gone during a transfer is `Code::disconnected`, any other
libusb failure `Code::io_error` with `libusb_strerror` in the message. Everything runs on the device thread (device model §4.1): sends are blocking
bulk transfers on `0x01` (1 s timeout), every wait reads `0x81` in slices of at most 20 ms and checks `stop_requested()` in every slice, and `0x82`
(the debug log) is read and dropped in the same slices — the firmware resets its transmit FIFO when neither IN endpoint was read for 100 ms (FW
`usb.c connection_okay`), so the plugin never leaves it unread for longer. A partial packet that has not grown for 250 ms is dropped and the decode
resynchronises (the FIFO reset can cut a stream mid-packet). `?record=` wraps the link: every packet sent and every packet received goes to the jsonl
(§5 Recordings).

### Packets

The plugin sends and receives these packets (types per FW `Protocol.hpp:573`; directions per DP §4). A command packet is answered with `Ack` (7, no
payload) when the firmware handled it, `Nack` (10) when it did not — a `Nack` is `Error{Code::device_error}`. The firmware drops a packet — an `Ack`
with it — when its 6 KB transmit FIFO is full (FW `usb.c:244`, observed on the bench 2026-12-13): a command whose `Ack` has not arrived after 5 s is
sent once more before the timeout is an error, and every packet the plugin sends is idempotent to a second send. The two request packets answer with
`Ack` first and then the data packet. The settings packets start a sweep; the device repeats the sweep on its own until `SetIdle` (FW `App.cpp:329`,
`VNA.cpp:427`, `SpectrumAnalyzer.cpp:485`), which is the native continuous mode. `DeviceStatus` (25) also arrives on its own: every second while the
device is idle or generating, every tenth point in the analyzer sweep and at the end of every network analyzer sweep (the status update flag is on by
default, FW `Hardware.cpp:24`, `Hardware.cpp:486`); the plugin never sends `StartStatusUpdates` (31) or `StopStatusUpdates` (30) and reads the
packets passively.

| Type | Name | Dir | Payload | Used for |
| --- | --- | --- | --- | --- |
| 15 | `RequestDeviceInfo` | H→D | — | open: identity and limits (§2b) |
| 5 | `DeviceInfo` | D→H | 57 (v14) | protocol version, firmware, hardware, the limits of §2a, `num_ports` |
| 26 | `RequestDeviceStatus` | H→D | — | read: a fresh status (§2c) |
| 25 | `DeviceStatus` | D→H | 6 sent (the union's largest member); hardware 1 uses the first 4: status bits + 3 temperatures | `status.pll_unlocked/level_error/adc_overload` (bits: 3 source locked, 4 LO1 locked, 5 ADC overload, 6 unlevel, FW `Protocol.hpp:222`) |
| 20 | `SetIdle` | H→D | — | stops every acquisition and switches every output off (§2b, §2c, §2d) |
| 2 | `SweepSettings` | H→D | 31 | starts a network analyzer sweep; `Ack`, then a `VNADatapoint` per point |
| 27 | `VNADatapoint` | D→H | 12 + 9 per receiver value, CRC field zero | one sweep point: frequency (or µs in zero span, the same 8 bytes), stimulus level in 1/100 dBm (2), point number (2), then **three arrays of equal length** (FW `Protocol.hpp:48`–`79`): all real parts (4 each), all imaginary parts (4 each), all description bytes (1 each); the count is `(payload − 12) / 9`. A description byte: stage in bits 5–7, source bits `P1 0x01`, `P2 0x02`, `P3 0x04`, `P4 0x08`, `REF 0x10` (FW `PacketConstants.h:42`); hardware 1 sends the port 1, port 2 and reference value of every stage, the reference value carrying all port bits (`0x13` in stage 0, FW `VNA.cpp:377`) |
| 13 | `SpectrumAnalyzerSettings` | H→D | 34 | starts an analyzer sweep; `Ack`, then a `SpectrumAnalyzerResult` per point |
| 14 | `SpectrumAnalyzerResult` | D→H | 26 | one sweep point: the four port levels as floats (1.0 = 0 dBm), frequency or µs in zero span, point number |
| 12 | `Generator` | H→D | 11 | generator mode: frequency, level in 1/100 dBm, configuration byte (bits 0–2 port, 0 = off; bit 3 amplitude correction) |

The configuration bytes and bitmaps, exactly as the firmware struct lays them out (FW `Protocol.hpp:155`, `:470`, `:192`):

- `SweepSettings`: `f_start` (8), `f_stop` (8), `points` (2), `if_bandwidth` (4), `cdbm_excitation_start` (2, 1/100 dBm), configuration (1: bit 0
  standby, bit 1 sync master, bit 2 suppress peaks, bit 3 fixed power, bit 4 log sweep, bits 5–6 sync mode), `stages` (2: bits 0–2 stage count minus
  one, bits 3–5 port 1 stage, bits 6–8 port 2 stage, bits 9–11 port 3, bits 12–14 port 4), `cdbm_excitation_stop` (2), `dwell_time` (2, µs).
- `SpectrumAnalyzerSettings`: `f_start` (8), `f_stop` (8), `RBW` (4), `pointNum` (2), configuration (2: bits 0–1 window, bit 2 signal ID, bits 3–5
  detector, bit 6 DFT, bit 7 apply receiver correction, bit 8 tracking generator enable, bit 9 apply source correction, bits 10–11 tracking generator
  port minus one, bits 12–13 sync mode, bit 14 sync master), `trackingGeneratorOffset` (8, Hz), `trackingPower` (2, 1/100 dBm).
- `Generator`: `frequency` (8), `cdBmLevel` (2), configuration (1).

The plugin sends: standby 0, sync mode 0, sync master 0, log sweep 0, dwell 0, signal ID 0, DFT 0, apply source correction 0 — the audit leaves the
last three to Q7d/Q7e (§3, §2e); suppress peaks 1 and fixed power 1 for a constant stimulus, exactly the GUI's defaults (GUI
`librevnausbdriver.cpp:30`–`31`, `librevnadriver.cpp:512`–`513`); apply receiver correction 1 and, in generator mode, amplitude correction 1, exactly
as the GUI sets them (GUI `librevnadriver.cpp:572`, `:607`); the detector, window, tracking generator and ports from the schema (§4).

**Never send** (the list of §5): `ClearFlash` (8), `FirmwarePacket` (6), `PerformFirmwareUpdate` (9), `ManualControl` (4) and the host-to-device
direction of `SourceCalPoint` (18), `ReceiverCalPoint` (19) and `FrequencyCorrection` (22) — the writes of the stored firmware, calibration and
correction tables and the manual hardware control. The guard `is_never_sent(PacketType)` runs before every send; the plugin also never sends
`RequestSourceCal`, `RequestReceiverCal`, `RequestFrequencyCorrection`, `Reference`, `SetTrigger`, `ClearTrigger`, `InitiateSweep`,
`RequestDeviceConfiguration`, `ResetDeviceConfiguration` or `PerformAction` (nothing needs them; the audit leaves them to Q7d/Q7e or to a service
view).

## 2a. Limits

Read once at open from `DeviceInfo`: frequency `limits_minFreq`..`limits_maxFreq` (0–6 GHz), stimulus and output level `limits_cdbm_min/100`..
`limits_cdbm_max/100` dBm (−40..0), IF bandwidth `limits_minIFBW`..`limits_maxIFBW` (6..50000 Hz), RBW `limits_minRBW`..`limits_maxRBW` (13..111500
Hz), points `limits_maxPoints` (4501), `num_ports` (2), `limits_maxDwellTime` (10239 µs, unused: dwell is Q7d). The firmware constants agree with the
recorded GUI values (FW `Hardware.hpp:72`). The plugin enforces no limit of its own: it clamps every value exactly where the GUI clamps it (§2c) and
sends what the device takes. A device reporting `hardware_version` other than 1 or `num_ports` other than 2 is `Error{Code::unsupported}` at open —
the schema describes the two-port hardware 1 unit.

## 2b. Open and close

`Driver::open` parses the address, opens the link (§2) and calls
`Result<std::unique_ptr<device::Device>> open_librevna(std::unique_ptr<PacketLink> link, device::Host &host, device::Progress &progress,
LibreVnaOptions options = {})`, with `struct LibreVnaOptions { std::chrono::milliseconds stall_limit{60000}; }` — the only knob left: how long a sweep
may stay silent before it is abandoned. Every wait of open checks `progress.stop_requested()` (a cancelled open closes the handle and changes nothing).

**Open and close change nothing on the device** (owner, Q4): open reads; close sends nothing at all.

Open sends exactly two command packets, both reads:

1. `RequestDeviceInfo` → `Ack`, `DeviceInfo`. The protocol version check (§2) runs here; the limits, the firmware version (`FW_major.FW_minor.FW_patch`)
   and the hardware string (`1 Rev.B`) are copied. `Schema::device_label` is `LibreVNA <hardware> (firmware <fw>)`, e.g.
   `LibreVNA 1 Rev.B (firmware 1.6.5)` — the label names the device, not any application beside it.
2. `RequestDeviceStatus` → `Ack`, `DeviceStatus`: the status copy (§2c).

Then a **100 ms observation window**: the link is read passively (no packet is sent). `VNADatapoint` packets mean the device still sweeps the network
analyzer from a session that ended without `SetIdle`: mode `network_analyzer`, `sweeping` true. `SpectrumAnalyzerResult` packets: mode `analyzer`,
`sweeping` true. Anything else or nothing: mode `network_analyzer` (the plugin's default) and `sweeping` false. The device does not report its mode or
its running state (§3); this observation is the only moment the plugin looks.

The settings copies start at what a fresh GUI held (recorded 2026-12-12): network analyzer 1 MHz–6 GHz, 501 points, IF bandwidth 1 kHz, stimulus
−40 dBm, average 1, `s_parameters.select` `forward` (the plugin's choice: port 1 only);
analyzer 950–1050 MHz, RBW 10 kHz, `kaiser`, `peak`, `clear_write`, average 1, tracking generator off at −20 dBm, offset 0, port 1; generator
1 GHz, −40 dBm (both recorded from a fresh GUI), port 1 (a plugin default), output off. `continuous` true, nothing armed, settings sequence 1, schema
built for the observed (or default) mode.

**Close** (the `Device` destructor): sends nothing — no `SetIdle`, no disconnect packet. It drops the buffered input, releases interface 0, closes the
handle and ends the libusb context; it returns within 200 ms, also during a sweep. The consequence of the owner's rule: a device left sweeping keeps
sweeping and a generator left on keeps outputting after close, until the next open's first write or acquire takes it over; every hardware test
switches its outputs off in its teardown (§5), and the stimulus levels stay inside the bench rules.

## 2c. Read, write, run

- `read(ids)` — the device reports nothing but its status, so the answer comes from the plugin's copies of what it sent (device model §4.2), except:
  `status.*` and `read({})` send `RequestDeviceStatus` and update the copy first; `mode` and `sweeping` answer the copies (the mode last set or
  observed at open, `sweeping` true from a settings packet until `SetIdle`); `calibration.active` answers `None` always (§4). A pending sweep stays
  pending; datapoints that arrive during a read join its accumulator (§2d).
- `write` applies the entries in the order below; results are in request order. An entry is `rejected` with a message naming the id and the reason when
  its id is unknown or read-only, its value has the wrong type, is not finite or is not one of its choices, it is `sweep.points` other than 1001 in
  the analyzer mode, or it belongs to another mode than the current one's (a `mode` entry in the same write counts, so a write may switch the mode and
  write the new mode's settings). A number outside its range is `coerced` to the limit the GUI's setter would clamp to (§2a: frequency edges, IF
  bandwidth, RBW, points 2..`maxPoints`, levels −40..0 dBm, `generator.offset` −`maxFreq`..`maxFreq`); the read-back is the copy, so a clamped entry
  reports `coerced` with the value the plugin now holds. A refused packet (`Nack`) makes its entries `rejected` with the `Nack`.
- Order: (1) `mode`; (2) `s_parameters.select`; (3) the window; (4) `sweep.points`; (5) `rbw`; (6) `if_bandwidth`; (7) `detector`, `dft_window`;
  (8) `trace[1].mode`; (9) `trace[1].average_count`; (10) `generator.frequency`, `generator.level`, `generator.offset`, `generator.port`,
  `generator.output`; (11) `continuous`: copy only.
- **Mode.** The entry switches the copy and sends `SetIdle` — the device stops every acquisition and switches every output off, and the copy's
  `generator.output` follows to false (in generator mode that value is the live output state; in analyzer mode the tracking generator's enable
  resets with the mode); the schema changes (device model §7). No settings packet is sent: the new mode's settings travel with its next sweep (§2d).
- **Window.** `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` act in request order on the held window exactly as before: one pair of edges,
  `start` keeps the stop, `stop` keeps the start, `center` keeps the span, `span` keeps the center; an inverted window collapses with the written edge
  winning (`plan_window`, unchanged); edges clamp to `MINF`..`MAXF` and round to 1 Hz; a negative `sweep.span` rejects every window entry. The device
  has no window rule of its own — the plugin computes the window and sends the edges in the settings packet.
- **Pending sweep.** A write with an entry of a `shapes_data` parameter first sends `SetIdle` when the device is not idle and drops the pending cycle
  (device model §4.2); in continuous operation the next `acquire` starts a new one with the new settings.
- **`s_parameters.select`** (network analyzer mode): `forward` measures `s11`, `s21` and excites port 1 only; `full` adds `s12`, `s22` and excites
  both ports (§2e). The change is a copy update plus a schema change (the stream's channels); there are no GUI traces to create any more.
- **Generator mode.** `generator.frequency`, `generator.level`, `generator.port`, `generator.output` update the copy and then send **one**
  `Generator` packet with all four values (the packet is the setter: frequency, level in 1/100 dBm, port 0 when the output is off, amplitude
  correction bit 1 as the GUI sets it). The output stays on until the next `Generator` packet or `SetIdle` — close does not switch it off (§2b).
- **Analyzer mode.** The tracking generator (`generator.output/level/offset/port`) lives inside `SpectrumAnalyzerSettings`: the write updates the
  copy, and the generator is on only while an analyzer sweep runs with the enable bit set. `generator.output` reads the copy; an idle stop (`SetIdle`,
  §2d) switches the emitted tone off while the copy's enable stays until the next sweep or a mode switch.
- **Read-back.** A write ends with the copies as read-back: an entry whose value differs from the request (`|a − b| ≤ 1e-6 + 1e-9·|a|`) is `coerced`
  with it. `changed` has every value that differs from the copy before the write. The settings sequence rises by one when the write sent a command for
  a `shapes_data` parameter or one of them changed. `schema_changed` is true after a mode switch and after a `s_parameters.select` change.
- `run("single_sweep")` sets `armed` and returns; in the generator mode and for any other action it is `Error{Code::invalid_argument}`.

## 2d. acquire

`acquire` delivers one frame per acquisition cycle. With `continuous` true a new cycle starts as soon as the last frame is delivered; with
`continuous` false a cycle starts when `armed`; with neither it does a read pass of at most 50 ms (status packets that arrived join the copies,
changes go to `sink.changed`) and returns — the runner calls it again after 1 s (device model §4.5). The generator mode does the same: it delivers no
frames.

**The cycle.** Start: when the device is not idle, `SetIdle` (a sweep a session left running is dropped, the stale datapoints are discarded); then
the mode's settings packet is sent from the copies (§2e for the field values) — it switches the device into the mode and starts the sweep. The
pending cycle records: start time (host clock), settings sequence, the settings copy and its provenance, the channel list, and an accumulator of
`average_count` passes. Wait: read packets in slices of at most 20 ms, checking `stop_requested()` in every slice.

- `VNADatapoint` / `SpectrumAnalyzerResult`: the point joins the accumulator at its `pointNum` (§2e). When the last point of a pass arrives
  (`pointNum` = points − 1) the pass is complete; after `average_count` passes the cycle ends: `SetIdle` (the device goes idle, the stimulus off),
  the frame is built and delivered, and the pending cycle is dropped.
- `DeviceStatus`: the status copy updates; a value that differs from the last reported one goes to `sink.changed(status ids, sequence)`.
- `Ack`, `Nack`: ignored (a command's own `Ack` was consumed by the sender).
- Progress: every 250 ms, `report((passes·points + point)/ (average_count·points), "sweeping")`, NaN never needed — the fraction is known.
- Stall: no packet at all for `stall_limit` (60 s): best-effort `SetIdle`, `Error{Code::timeout}`, the cycle is dropped.
- `pause`: return at once, the cycle stays pending and **the device keeps sweeping** (pause does not abort); the next `acquire` collects it.
- `idle`: `SetIdle` when a cycle is pending or the device runs, the cycle is dropped, return.
- `close`/`cancel`: return `Error{Code::cancelled}` at once, dropping the cycle; the destructor closes the handle (§2b).

**Frames.** Analyzer mode: stream `spectrum`, one channel `trace[1]`, unit `dBm`, `x` a `Grid` from the first to the last frequency and unit `Hz` (the
firmware computes every point's frequency in integer Hz, `SpectrumAnalyzer.cpp:458`, `VNA.cpp:61`: the plugin builds the `Grid` from the first and last
reported frequency, and every point's frequency lies on it within 1 Hz); 1001 points. Network analyzer mode: stream `s_parameters`, channels `s11`, `s21`
(and `s12`, `s22` with `full`), complex linear, unit `""`, `x` in `Hz` as a `Grid`. **Zero span** (`sweep.start` = `sweep.stop`; the firmware's own rule
for the network analyzer mode additionally requires `cdbm_excitation_start == cdbm_excitation_stop`, FW `VNA.cpp:217`, which the plugin's single stimulus
level always satisfies): the device reports the time since the first point in µs (`VNADatapoint.frequency`/`SpectrumAnalyzerResult.frequency` is the
`us` union member, FW `VNA.cpp:379`, `SpectrumAnalyzer.cpp:447`); the frame's `x`
is that list of times in seconds (`Axis` points, unit `s`) — the owner's "natively if the protocol offers it" branch of the zero-span decision: the
device model §6 `Grid{0, sweep_time, count}` form prescribes a `sweep_time` parameter this device does not carry (§4, "Not offered"), and the
device's own timestamps are the native axis; 1001 points. The owner scoped zero span to the analyzer mode; the network analyzer mode gets the same
native time axis for free. `provenance` carries every `shapes_data` value of the cycle start;
`settings_sequence` the sequence at the start; `overload` the latest `ADC_overload` status bit; `uncalibrated` true in the network analyzer mode
(there is no error correction anywhere in the plugin until Q8), false in the analyzer mode; `complete` false when a pass lost points (a dropped USB
transfer; the frame carries the points that arrived, at their `pointNum` positions); `gap` stays false.

## 2e. What the plugin computes (the GUI's lines it follows)

- **S-parameters** from the receiver values, exactly as the GUI assembles them (GUI `librevnadriver.cpp:764`–`796`): for every excited port `j` with
  its stage `s_j` (from `s_parameters.select`: `forward` excites `{1}`, stage count 0; `full` excites `{1, 2}`, port 1 in stage 0, port 2 in stage 1 —
  GUI `librevnadriver.cpp:490`–`520`, `vna.cpp:1990`–`2009` with `tracemodel.cpp:229`): `S_ij = receiver(i, stage s_j) / reference(j, stage s_j)`,
  both found by the firmware's own lookup (FW `Protocol.hpp:81`–`97`: the description byte's stage field equals `s_j` and its source bits contain the
  port bit and, for the reference, bit 4; first match in packet order wins). The reference value of hardware 1 carries all port bits (`0x13` in stage
  0, FW `VNA.cpp:377`), so the mask `(1 << port) | 0x10` matches it for both ports. `i` runs over the device's ports (2). No calibration is applied:
  the GUI's `cal.correctMeasurement` (GUI `vna.cpp:1063`) is the error correction of Q8; the plugin delivers the raw ratio, and the frame
  says `uncalibrated`.
- **SA levels** in dBm: the device's float is a voltage scaled so that 1.0 = 0 dBm (GUI `devicedriver.h:390`–`392`), and the GUI displays
  `20·log10` of it (`util.h:30`–`35`); the plugin does the same. The firmware scales the raw ADC magnitudes by `/253e6` (FW
  `SpectrumAnalyzer.cpp:460`–`462`) — an empirical constant inside the device's own number, not the plugin's business.
- **Amplitude corrections** are the device's stored tables, applied by the firmware, never written by the plugin: with the `ARC` bit (apply receiver
  correction) the firmware multiplies the port levels by `10^(correction/100/20)` at the point's frequency, interpolating the stored table (FW
  `SpectrumAnalyzer.cpp:463`–`467`, `Cal.cpp:71`–`97`, correction points in 10 Hz steps); the GUI always sets `ARC` (GUI `librevnadriver.cpp:572`),
  so the plugin sets it too. With the generator's `AC` bit the firmware adds the source correction to the output level (FW `Hardware.cpp:272`–`279`);
  the GUI always sets it (GUI `librevnadriver.cpp:607`), so the plugin sets it too. The GUI never sets `ASC` (source correction on the tracking
  generator) — the plugin does not either. Reading or writing the tables (`RequestSourceCal`, `RequestReceiverCal`, `RequestFrequencyCorrection` and
  the write direction of the point packets) is on the never-send list or left to Q7e/Q8.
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
  linear level per point, `min_hold` the smaller, across cycles; `clear_write` overwrites. The hold persists until a `shapes_data` write resets it
  (the GUI's `ResetLiveTraces`, GUI `spectrumanalyzer.cpp:941`); the dBm conversion follows the hold, so holding in linear or in dB gives the same
  trace. The network analyzer mode has no trace mode row (it stays "later", §4).
- **Zero span**: native, §2d — the device's µs timestamps are the axis.
- **Frequencies**: the device computes them per point (linear interpolation, log when the log bit is set — which the plugin never sets; FW
  `VNA.cpp:59`–`73`, `SpectrumAnalyzer.cpp:458`); the plugin reads them from the packets.
- **Status**: the device computes the flags (FW `Hardware.cpp getDeviceStatus`); the plugin maps them like the GUI's flags (GUI `librevnadriver.cpp:305`–
  `358`): `status.pll_unlocked` = source or LO1 not locked, `status.level_error` = unlevel, `status.adc_overload` = ADC overload.

## 2f. Packets per open, per write and per frame

| | Count |
| --- | --- |
| Per open | 2 command packets (`RequestDeviceInfo`, `RequestDeviceStatus`), the `Ack`s and the two data packets, then the 100 ms observation (0 packets sent) |
| Per write | `SetIdle` when the device runs and a `shapes_data` entry follows (1), `SetIdle` for a `mode` entry (1), one `Generator` packet for generator-mode entries (1) — a settings entry sends nothing: the copies carry it into the next settings packet, and the read-back is the copies (§2c) |
| Per frame (analyzer and network analyzer) | the settings packet (1), `SetIdle` at the cycle end (1), the points and status packets arrive on their own; a cycle that had to stop a running device adds its `SetIdle` (1) |
| Per read | `RequestDeviceStatus` (1) for `status.*` and `read({})`, none otherwise |
| Per status poll | none — the device sends `DeviceStatus` on its own (§2) |

## 3. Quirks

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
- **The device loops its sweeps.** A settings packet starts a sweep that repeats on its own until `SetIdle` (FW `App.cpp:329`–`334` restarts the last
  measurement packet on the 1 s hardware timeout; `VNA::Work` and `SA::Work` start the next pass directly). `acquire`'s cycle counts passes itself;
  there is no "sweep finished" packet.
- **The GUI's defaults the plugin does not replicate**: signal ID (the GUI's driver default is on, GUI `librevnausbdriver.cpp:29`; the audit leaves
  it to Q7d) and the DFT speed-up for RBW ≤ 3 kHz (GUI default on, `librevnausbdriver.cpp:32`–`33`; Q7e). Both change what the device measures near
  images and at low RBW; §6's comparisons avoid both (a signal far from any image, RBW above 3 kHz).
- **The analyzer's point count**: the GUI asks for `span + 1` points below a 1001 Hz span (GUI `librevnadriver.cpp:556`–`561`); the plugin always
  asks for 1001, the schema's one allowed value. Below a 1 kHz span the device bins 1001 reported points into fewer samples; the trace is oversampled,
  not wrong.
- **The device rounds the RBW**: it picks a sample count that is a multiple of 16 and caps it, so the real RBW differs slightly from the requested one
  (FW `SpectrumAnalyzer.cpp:250`–`259`); the levels belong to the real RBW. The GUI never shows the real RBW either; the plugin reports the requested
  value (the schema's `rbw`).
- **Levels can be extremely negative**: with no signal at a point the detector's float is near zero and `20·log10` reaches −700 dBm; the GUI plots it
  the same way. Not an error, not clamped.
- **−40 dBm is the device's minimum stimulus level** (`limits_cdbm_min`, FW `Hardware.hpp:84`) and the level a fresh GUI holds; the copies start
  there and a test writes the level it needs (§5).
- **Unplugging during a sweep** is `Code::disconnected` from the link (`LIBUSB_ERROR_NO_DEVICE`), like every other plugin's lost device; a cycle
  whose device stays silent for `stall_limit` is abandoned with `Code::timeout` (§2d).

## 4. Schema

The ids, kinds, units, tags and streams follow the device model §5 spellings; the table marks what the native driver changes. No groups.

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Set by (packet field) | Step |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `mode` | choice | `analyzer`, `network_analyzer`, `generator` | rw | yes | `device.mode` | the settings packet of the mode; `SetIdle` on the switch | P5r |
| `sweeping` | boolean | the acquisition runs; the stimulus is on while a sweep runs | r | no | | plugin's run flag (§2c) | P5r |
| `firmware`, `hardware` | text | e.g. `1.6.5`, `1 Rev.B` | r | no | | `DeviceInfo` at open | P5r |
| `status.pll_unlocked`, `status.level_error` | boolean | | r | no | | `DeviceStatus` bits (§2e) | P5r |
| `status.adc_overload` | boolean | | r | no | | `DeviceStatus` bit (also the frame's `overload`) | P5r |
| `temperature.source`, `temperature.lo`, `temperature.cpu` | real, °C | | r | no | | `DeviceStatus` (hardware 1 carries them) | later (Q7d) |
| `reference.input`, `reference.output` | choice | `internal`, `external`, `auto`; 0, 10, 100 MHz | rw | yes | | `Reference` packet | later (Q7d) |
| **network analyzer** | | | | | | | |
| `sweep.start`, `sweep.stop` | real, Hz | `MINF` to `MAXF` | rw | yes | `spectrum.start`, `spectrum.stop` | `SweepSettings.f_start/f_stop` | P5r |
| `sweep.center`, `sweep.span` | real, Hz | span 0 to `MAXF − MINF` | rw | yes | `spectrum.center`, `spectrum.span` | derived from start and stop | P5r |
| `sweep.points` | integer | 2 to `MAXP` | rw | yes | `spectrum.points` | `SweepSettings.points` | P5r |
| `if_bandwidth` | real, Hz, log scale | `MINIFBW` to `MAXIFBW` | rw | yes | `vna.if_bandwidth` | `SweepSettings.if_bandwidth` | P5r |
| `trace[1].average_count` | integer | 1 and up; the plugin's passes per frame (§2e) | rw | yes | `spectrum.average_count` | copy only (the device does not average) | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced; the stimulus, on during a sweep | rw | yes | `generator.level` | `SweepSettings.cdbm_excitation_start/stop` | P5r |
| `s_parameters.select` | choice | `forward` (s11, s21), `full` (all four) — the device has fixed ports, so there is no third choice | rw | yes | `vna.parameters` | the excited ports and stages of `SweepSettings` | P5r |
| `calibration.active` | text | `None` always: the plugin applies no error correction (Q8 computes it in the server), and the network analyzer frame says `uncalibrated` | r | yes | `vna.calibration` | — | P5r |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` (§2d) | P5r |
| stream `s_parameters` | `s11`, `s21`, `s12`, `s22`: complex, linear, vs Hz | the plugin's computation (§2e) | | | | settings packet, datapoints | P5r |
| `dwell_time` | real, s | | rw | yes | | `SweepSettings.dwell_time` (the device takes it; the field exists in v14) | later (Q7d) |
| `sweep.spacing`, `sweep.type` | choice | `linear`, `log`; `frequency`, `power` | rw | yes | | `SweepSettings` log bit, power fields | later (Q7d) |
| `trace[n].mode` | choice | `clear_write`, `max_hold`, `min_hold` | rw | yes | `spectrum.trace_mode` | | later |
| `calibration.load` | action, argument file | | | | | Q8 computes it in the server | later (Q8) |
| calibration with standards, de-embedding | | | | | | Q8: the server computes it from the raw data | later (Q8) |
| **analyzer** | | | | | | | |
| `sweep.start`, `sweep.stop`, `sweep.center`, `sweep.span` | real, Hz | `MINF` to `MAXF`; span 0 to `MAXF − MINF`; span 0 is the native zero span (§2d) | rw | yes | `spectrum.start`…`span` | `SpectrumAnalyzerSettings.f_start/f_stop` | P5r |
| `sweep.points` | integer | `allowed` 1001 | rw | yes | `spectrum.points` | `SpectrumAnalyzerSettings.pointNum` (always 1001, §3) | P5r |
| `rbw` | real, Hz, log scale | `MINRBW` to `MAXRBW`; no automatic RBW; the device rounds it (§3) | rw | yes | `spectrum.rbw` | `SpectrumAnalyzerSettings.RBW` | P5r |
| `detector` | choice | `peak`, `neg_peak`, `normal`, `sample`, `average` (`tag_value` `vendor:average`) | rw | yes | `spectrum.detector` | the configuration bits (device computes, §2e) | P5r |
| `dft_window` | choice | `none`, `kaiser`, `hann`, `flattop` | rw | yes | | the configuration bits | P5r |
| `trace[1].mode` | choice | `clear_write`, `max_hold`, `min_hold` | rw | yes | `spectrum.trace_mode` | copy only (the plugin holds, §2e) | P5r |
| `trace[1].average_count` | integer | 1 and up | rw | yes | `spectrum.average_count` | copy only | P5r |
| `continuous`; action `single_sweep` | boolean, default true | | rw | no | `spectrum.continuous`, `spectrum.single_sweep` | copy; `armed` | P5r |
| stream `spectrum` | `trace[1]` in dBm vs Hz (vs s in zero span) | port 1 level, `ARC` applied by the device (§2e) | | | | settings packet, results | P5r |
| `signal_id` | boolean | image rejection | rw | yes | | the configuration bit | later (Q7d) |
| `trace[2]` (`PORT2`) and its channel | | the device sends port 2 in every result | | | | | later (Q7d) |
| `generator.output` | boolean | the tracking generator is on while an analyzer sweep runs | rw | yes | `generator.output` | the configuration bit | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `trackingPower` | P5r |
| `generator.offset` | real, Hz | −`MAXF` to `MAXF`, coerced | rw | yes | | `trackingGeneratorOffset` | P5r |
| `generator.port` | choice | `port1`, `port2` | rw | yes | | the configuration bits (minus one) | P5r |
| tracking generator normalization | | | | | | Q7d | later |
| **generator** | | | | | | | |
| `generator.frequency` | real, Hz | `MINF` to `MAXF` | rw | yes | `generator.frequency` | `Generator.frequency` | P5r |
| `generator.level` | real, dBm | `MINPOW` to `MAXPOW`, coerced | rw | yes | `generator.level` | `Generator.cdBmLevel` | P5r |
| `generator.port` | choice | `port1`, `port2`; kept while the output is off | rw | yes | | the configuration bits | P5r |
| `generator.output` | boolean | the output is on until the next packet or `SetIdle` (§2b, §2c) | rw | yes | `generator.output` | the configuration bits (0 = off) | P5r |

Not offered: `ref_level`, `display.range`, `attenuation`, `preamp`, `sweep_time`, `rbw.auto`, `unit.power` — the LibreVNA has none of them.

`calibration.active` keeps its text kind (the schema is unchanged) and reads `None` always: no error correction is active, which is what the Q4
decision's "`calibration.active` reads false" means here — the network analyzer frames carry `uncalibrated` true (§2d).

## 5. Safety and tests

### Safety and the never-send list ([bench rules](../development/hardware_bench.md))

- **The never-send list** (owner, Q4): the firmware update packets `ClearFlash` (8), `FirmwarePacket` (6), `PerformFirmwareUpdate` (9); the writes of
  the stored calibration and correction tables — `SourceCalPoint` (18), `ReceiverCalPoint` (19), `FrequencyCorrection` (22) in the host-to-device
  direction; and `ManualControl` (4), the manual hardware control. `is_never_sent(PacketType)` implements it; every send passes the guard, a match is
  `Error{Code::device_error}` (`refusing to send <name>: it is on the never-send list`) and nothing goes on the wire. The unit tests check the list in
  both directions and scan every packet the plugin can build (§5 Unit tests). The device's tables are only ever read by the firmware itself (the
  `ARC`/`AC` bits, §2e); the plugin never writes them.
- **The plugin limits nothing beyond the device.** Levels range over the device's own limits (§2a); the generator, the tracking generator and the
  stimulus can be switched on; a write is sent as the user asks.
- **Bench facts.** Port 1 goes through a 3 dB attenuator to port 2 (`librevna_thru`); the owner allows the generator and either port's stimulus.
- **Level rules of the tests (not of the plugin).** A hardware test writes port 1 at −30 dBm or below (port 2 then sees at most −33 dBm;
  rule 1: at most −10 dBm), switches its outputs off at the end (the fixture's teardown, also on failure) and needs no other device. A test never
  assumes a configuration: it writes the state it needs first.
- Open and close change nothing on the device (§2b): close sends nothing, so a test that leaves an output on must switch it off in its teardown — the
  fixture does (`generator.output` false where the mode has it, which sends the `Generator` packet with port 0).
- The LibreCAL (`1209:4122`) is never touched: discovery never lists it, the plugin opens no serial port.
- Every hardware test has a CTest `TIMEOUT`.
- Windows: the device needs a WinUSB driver; the path is unverified (no Windows CI yet, plan P12).

### Unit tests (suite `LibreVna`, `rfbench_ut_librevna`)

- Layout as the [plugin guide](../plugin_guide.md): `plugins/librevna/` with `src/` (`address.cpp`, `packet.cpp`, `link.cpp`, `librevna_device.cpp`,
  `settings.cpp`, `compute.cpp`, `schema.cpp`, `window.cpp`, `read_write.cpp`, `acquire.cpp`, `driver.cpp`, `plugin.cpp`),
  `src/include/rfbench/plugins/librevna/` (`librevna_device.hpp`, `librevna_protocol.hpp`), `src/include_private/` — flat, as in tinysa and sim —
  (`librevna_internal.hpp`, `link.hpp`, `compute.hpp`), `tests/`
  (`ut_pure.cpp`, `ut_compute.cpp`, `ut_open.cpp`, `ut_write.cpp`, `ut_acquire.cpp`, `ut_replay.cpp`, `fake_device.hpp`, `test_support.hpp`),
  `tests/data/`.
- **Scripted device.** `fake_device.hpp` is a stateful stand-in for the LibreVNA, scripted from this document, not recorded: it keeps the settings the
  plugin sent, answers the requests with `Ack`/`DeviceInfo`/`DeviceStatus` packets, and generates `VNADatapoint`/`SpectrumAnalyzerResult` packets for
  the sweeps it is told to run. It implements `PacketLink`, logs every packet it receives and flags a packet type it does not list or that is on the
  never-send list. Its `ut_*.cpp` tests carry that remark in their top comment.
- **Recordings.** `tests/data/ALibreVna<HardwareTest>.jsonl` is a copy of the file the hardware test recorded. The format is the jsonl of §2's
  recorder: a header line `{"rfbench_packet_recording":1}`, then one line per packet, `{"t":<seconds since the start>,"dir":"tx"|"rx","hex":<the
  packet bytes>}`, and `"eof"`/`"error"` lines for a link that is gone — the shape of `transport::record`, but per packet: `transport::record` wraps a
  `Stream`, whose reads are delimited by a separator the binary protocol does not have. Replay is strict: a send that differs from the recording's next
  `tx` fails the test. `NoLibreVnaRecordingContainsAnUnlistedPacket` feeds every packet of every recording to the guard. `ut_replay.cpp` replays the
  open and the mode switches of the bench through `ReplayLink`.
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
  axis).

### Hardware tests (suite `LibreVnaHardware`, `rfbench_hw_librevna`)

- Two tiers (plan P5h2). **Basic** (label `hardware`, `TIMEOUT 180`; the runner test also `hw_long`): communication and the plugin's own behaviour, no
  assertion about what is cabled to the RF ports; a sweep's own stimulus is on while it runs at the level the test writes (port 1 at −30 dBm or below,
  bench rule 3), and the generator test additionally switches the generator output on (the owner allows it, Bench facts above).
  **Advanced** (label `hardware_rf`): skip unless `RFBENCH_RF_SETUP` names `librevna_thru` (fitted, §1). Three `gtest_discover_tests` calls in `plugins/librevna/CMakeLists.txt` as before.
  Every test skips unless `RFBENCH_HARDWARE=1` and `discover` lists a `librevna:` address, with a message naming what is missing; recordings go to
  `$RFBENCH_RECORD_DIR/<test>.jsonl` when set. No test needs another device open at once.
- **Test rules, not plugin rules.** A test never assumes a configuration: it writes the state it needs first. Port 1 stays at −30 dBm or below. The
  fixture's teardown writes `generator.output` false where the mode has it and destroys the device.
- **Standard network analyzer write**: `mode` `network_analyzer`, `sweep.start` 400 MHz, `sweep.stop` 500 MHz, `sweep.points` 101, `if_bandwidth`
  10 kHz, `trace[1].average_count` 1, `generator.level` −30 dBm. **Standard analyzer write**: `mode` `analyzer`, `sweep.center` 433.92 MHz,
  `sweep.span` 2 MHz, `rbw` 100 kHz, `detector` `peak`, `trace[1].average_count` 1.

| Test | Tier | What it does and expects |
| --- | --- | --- |
| `ALibreVnaIsDiscoveredAndOpens` | basic | `discover`: one entry for the serial; `Driver::open` in < 15 s (logged); the label starts `LibreVNA `; `read({})` has every readable id; then close and re-open: the same values, open < 15 s again |
| `ALibreVnaSweepsTheAnalyzerOnce` | basic | standard analyzer write; one frame: 1001 finite levels, `x` equals the window; `sweeping` false after `idle`; duration logged |
| `ALibreVnaSweepsTheNetworkAnalyzerOnce` | basic | standard network analyzer write; one frame: channels `s11`, `s21`, 101 finite complex points each, `x` equals the window, `uncalibrated`; `sweeping` false after `idle`; duration logged |
| `ALibreVnaReadsBackAndCoercesEverySetting` | basic | IF bandwidth 0.001 Hz, 1 point and −90 dBm are `coerced`; window start above stop; RBW 1 Hz `coerced`; detector, trace mode and RBW read back |
| `ALibreVnaSwitchesModes` | basic | analyzer → network analyzer → analyzer → generator → analyzer; each mode reads back and the schema has the mode's ids; the generator output reads false after the switch back |
| `ALibreVnaWritesBackTheS12AndS22Traces` | basic | `s_parameters.select` `full`: four channels, one frame; `forward`: two |
| `ALibreVnaDrivesTheGeneratorAndLeavesItOff` | basic | generator mode: frequency 433.92 MHz, level −30 dBm, port 2 (the antenna, owner allows it), output on; read back; output off; after close and re-open the output reads false (the copy) |
| `ALibreVnaCloseDuringASweepReturnsWithin200Ms` | basic | analyzer, RBW 13 Hz at 2 MHz span, `acquire` on a thread; 2 s in, a `close` request: `acquire` returns within 200 ms, the destructor within 200 ms |
| `ALibreVnaRunsInARunnerForSixtySeconds` (`hw_long`) | basic | network analyzer, standard write, a `DeviceRunner`: ≥ 1 frame within 15 s; a `write` of `if_bandwidth` 20 kHz during acquisition delivers its values; at 30 s `continuous` false: no frame until 55 s; sequences non-decreasing; never `unresponsive` |
| `ALibreVnaMeasuresTheThruOfPortOneToPortTwo` | `hardware_rf`, `librevna_thru` | standard network analyzer write; the median of \|S21\| in dB is above −15 dB; skips unless `RFBENCH_RF_SETUP` names the thru (passes on the bench, 2026-12-13) |

### Recordings made

`ALibreVnaIsDiscoveredAndOpens`, `…SweepsTheAnalyzerOnce`, `…SweepsTheNetworkAnalyzerOnce`, `…ReadsBackAndCoercesEverySetting`, `…SwitchesModes`,
`…WritesBackTheS12AndS22Traces`, `…DrivesTheGeneratorAndLeavesItOff`, `…CloseDuringASweepReturnsWithin200Ms`, copied to `tests/data/` (re-made for
Q4; the GUI-era recordings are deleted). `ut_replay.cpp` replays the first and the fifth.

## 6. Verification against LibreVNA-GUI

The GUI is run by hand for the comparison only (it and the plugin cannot hold the device at the same time: one closes before the other opens). Same
settings, same device state, one bench run per mode; the numbers land here with the date.

**Bench run of 2026-12-13** (firmware 1.6.5, hardware 1 Rev.B, serial 209D30805532). The GUI (v1.6.5, its SCPI server on port 19542) took the device
first and was killed by the PID the run started before the plugin's native USB driver opened it; the plugin's run ended with its outputs off.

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
leaves signal ID off (the Q7d row). A broadband noise floor contains those images, so with signal ID off the plugin's floor keeps the image power the GUI's
moves away — the higher floor, in the direction signal ID predicts. The dBm conversion itself is the same in both — `20·log10` of the device's
receiver-corrected linear level — and it is verified independently by the VNA agreement above and by the §2e unit tests; §7 L4 stays the open row for how
far signal ID moves the levels near an image.

## 7. Open questions

Settled by this document's sources and the bench runs of 2026-12-12/13: the zero span question Q11 of the old document (the device reports µs per
point natively, §2d); the protocol version (14, checked at open); the firmware's packet layouts (§2, from the FW source at the tag the bench runs).

Not settled; each is measured by the test named and written into the place named before the code relies on it:

| Id | Question | Test | Lands in |
| --- | --- | --- | --- |
| L1 | The device reports protocol version 14, firmware 1.6.5 and the limits of §2a on the bench unit | `ALibreVnaIsDiscoveredAndOpens` (logged) | §1, §2 |
| L2 | Sweep times of the native driver (the old GUI-era numbers: 5.25 s for 2 MHz at RBW 100 kHz, 0.77 s for 101 points at 10 kHz) and the packet rate at the highest IF bandwidth | `…SweepsTheAnalyzerOnce`, `…SweepsTheNetworkAnalyzerOnce` (logged) | §2, §3 |
| L3 | The GUI comparison numbers of §6 | the manual runs of §6 | §6 |
| L4 | How far the missing signal ID and DFT (§3) move the analyzer levels near an image and below 3 kHz RBW — the Q7d/Q7e rows stay open either way | an analyzer sweep at RBW 1 kHz with the GUI's defaults | §3, audit |
| L5 | The Ethernet transport of DP §2.2 (ports 19544/19545, SSDP discovery): the audit marks it Q4, the owner's decision of Q4 says one path, USB — it stays unimplemented; if it is ever wanted it needs a new decision | — | §1, audit |
| L6 | `limits_maxDwellTime` is 10239 µs per the firmware; the dwell time row is Q7d and unverified against a slow DUT | — | audit |