# Remote instruments

## Principle

The engine, the signal processing and the measurements run on the user's machine. An instrument elsewhere is reached
through the thinnest link that carries its data: directly over the network when it has a LAN port, through a **relay**
next to it otherwise. The relay is a small program, `rfb-relay`, on a Raspberry Pi, a mini-PC or any computer the
instrument is plugged into. It forwards and hosts; it does not measure.

## What crosses the link

| Instrument | Link | What the relay does | Data rate |
| --- | --- | --- | --- |
| LAN analyzer (SCPI) | direct; across networks a VPN, or an SSH tunnel for raw socket and HiSLIP (VXI-11 uses dynamic ports and needs a VPN) | nothing: no relay needed | a 1 001-point trace is 4–20 kB per sweep |
| USB serial (tinySA, NanoVNA) | relay, **transport mode** | forwards the byte stream of the port over TCP | below 1 MB/s |
| USBTMC, GPIB | relay, **transport mode** | serves the device as a VXI-11 or HiSLIP instrument, keeping message boundaries, status byte, device clear and service requests; the engine uses its LAN clients for it | below 1 MB/s |
| SDR through SoapySDR, vendor-library device (Tektronix RSA, Signal Hound) | relay, **driver mode** | hosts the driver plugin and serves its capabilities over the driver protocol | up to the IQ rate, see below |

The relay announces itself on the LAN, so its instruments appear in the engine's discovery list like local ones.
SoapyRemote also reaches SDRs over a network, without authentication or encryption; RFBench accepts it as a SoapySDR
device on a trusted network, and uses the relay everywhere else.

## The bandwidth budget

| Source | Raw rate | Same machine (shared memory) | Gigabit Ethernet (about 110 MB/s) | 10 Gigabit Ethernet (about 1.1 GB/s) |
| --- | --- | --- | --- | --- |
| RSA306/500A at 56 MS/s, 16-bit IQ | 224 MB/s | ✅ | ❌ | ✅ |
| RSA at 14 MS/s | 56 MB/s | ✅ | ✅ | ✅ |
| USRP B210 at 30 MS/s, 16-bit IQ | 120 MB/s | ✅ | ❌ | ✅ |
| HackRF at 20 MS/s, 8-bit IQ | 40 MB/s | ✅ | ✅ | ✅ |
| Spectrum trace, 10 001 points at 30 per second | 1.2 MB/s | ✅ | ✅ | ✅ |

The model is the same on every link: a relay on the engine's machine passes data through shared memory at any rate, and
a remote relay needs a link that carries the rate the user asks for. The engine compares the requested IQ rate with the
throughput it measures on the link; when the link is too slow, the user chooses between letting the device decimate
(the RSA's IQ streaming bandwidth and an SDR's sample rate are set so that the stream fits, and the engine stitches
narrower segments for a wide span) and a faster link, and the engine never drops IQ silently. A measurement that needs
full-rate IQ over a slow link (CCDF over 40 MHz, a frequency mask trigger at full bandwidth) runs with the engine next
to the instrument, which is the headless topology of the [vision](../vision.md#deployment).

## The driver protocol

The relay in driver mode and the engine speak the same protocol as the [API](interfaces.md#api): JSON-RPC 2.0 with
binary frames, here carrying capability calls (settings in, applied settings out, acquisitions, events) instead of
client requests. Its methods are generated from the same schema as the C++ capability interfaces, so a driver behaves
the same in process and behind a relay.

- The connection starts with a handshake that exchanges the protocol version (major and minor), the relay's identity,
  its instruments and the capability IDs each side implements. A different major version is refused; minor versions
  add methods only. Capability versions are matched and adapted as in process
  ([capabilities in code](../development/architecture.md#capabilities-in-code)): the schema keeps every published
  capability version, so both sides can still speak an older one.
- Every call has a timeout; a driver declares longer ones for slow operations (a long sweep, a calibration step).
- The relay sends a heartbeat. When the link drops, the relay switches every output off; the engine marks the
  instrument disconnected, reconnects, and reapplies the last settings before it delivers results again.

## Ownership

A relay serves each instrument to one engine at a time, the same controller model as inside an engine
([sessions](instruments.md#sessions-and-sharing)) one level down. An engine holds an instrument with a lease it renews;
another engine can take it over only when the lease expires or the user forces it, and the holder is told.

## Platform limits

A relay in driver mode needs the vendor library for its platform: Tektronix ships the RSA API for Linux only on
x86_64 (its download page offers no other architecture), so an RSA relay is an x86_64 mini-PC or a Windows machine,
not a Raspberry Pi. Transport mode has no such limit.

## Security

A relay accepts connections only from engines that hold its pairing token, over TLS with a certificate the relay
generates and the engine pins at pairing. It applies the same output and command safety limits as the engine, so that a
relay left on a network cannot be used to switch on a generator.

## Starting relays

The user starts nothing but the engine: when a driver must run in a process of its own (a vendor library whose symbols
clash with other libraries or that allows one device per process, as the Linux RSA API 1.0.0014 does, or a driver that
crashed), the engine starts a relay on its own machine, supervises it and stops it
([isolated drivers](../development/architecture.md#isolated-drivers)). On a machine next to a remote instrument the
user starts `rfb-relay` alone, headless, as a service or by hand; it needs no engine of its own, announces itself, and
the engine pairs with it once.
