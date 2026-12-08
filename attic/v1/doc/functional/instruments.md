# Instruments

The API server and the GUI that present most of this are frozen: built only with `RFBENCH_SERVER=ON`
([the MVP plan](../development/mvp_plan.md)).

## Model

An **instrument** is one connected device. It has an identity (vendor, model, serial number, firmware, options) and
offers one or more **capabilities**. A capability is a set of settings, actions and results with the same meaning on
every device that offers it. Clients ask an instrument which capabilities it has and use only those.

A client addresses a **capability instance**: one of the device's concrete ports or channels of a class, named by the
class ID, a number within the class and a name for people — `iq.v1#0 "rx0"`, `signal_source.v1#0 "port1"`. An
instrument with two receive channels has two `iq` instances; every call on a capability says which instance it
concerns.

| Capability | What it gives | Typical devices |
| --- | --- | --- |
| `spectrum` | a swept or FFT spectrum trace over a frequency range | swept SAs, tinySA, RTSAs, SDRs (through the engine) |
| `iq` | a stream or block of complex samples at a center frequency | RTSAs, SDRs, SAs with an IQ analyzer |
| `native_measurement` | measurements computed by the instrument (channel power, ACP, OBW, ...) | swept SAs with measurement personalities |
| `s_parameters` | complex S-parameters over a frequency sweep | VNAs, FSH and FieldFox with the VNA option, LibreVNA, NanoVNA |
| `tracking_generator` | a source that follows the sweep | SAs with a TG, RSA500A/600A, SDRs with TX |
| `signal_source` | a CW or modulated output at a set frequency and level | signal generators, LibreVNA, tinySA |
| `waveform` | a triggered record of several channels at once, each with its own scale and offset | oscilloscopes, the scope inputs of AWGs |
| `power_sensor` | an absolute power reading | power meters and sensors |
| `noise_source` | a switched noise source with its ENR table | noise sources driven by an SA |
| `raw` | the device's own commands, passed through | devices driven by commands (SCPI, the tinySA and NanoVNA shells); a vendor-library device offers device settings instead |

A device whose modes exclude each other (an FSH in spectrum or VNA mode, LibreVNA) offers all its capabilities; the
controller switches the mode by configuring a capability of the other mode, the instrument reports the switch as an
event because it can reset settings, and the capabilities of the inactive mode refuse everything but their limits.

The engine adds capabilities a device lacks when it has the data for them: `spectrum` from `iq`
([virtual spectrum analyzer](#virtual-spectrum-analyzer)), scalar `s_parameters` (|S21|, |S11| with a bridge) from
`spectrum` and `tracking_generator`.

## Settings

Every setting has a name with its unit (`center_hz`, `rbw_hz`, `reference_level_dbm`), a range or a list of allowed
values that the instrument reports, and an `auto` state where the instrument couples it to others (RBW to span, sweep
time to RBW).

Setting a value returns the value the instrument applied. The engine reads it back from the instrument when the
instrument rounds (an RBW of 1.2 kHz requested, 1 kHz applied), and computes it when the driver knows the rule. Clients
never assume that what they asked for is what they got.

Settings of the `spectrum` capability:

| Setting | Meaning |
| --- | --- |
| `center_hz`, `span_hz` (or `start_hz`, `stop_hz`) | frequency range; a span of 0 is the time domain at one frequency |
| `points` | trace points |
| `rbw_hz`, `vbw_hz` | resolution bandwidth at −3 dB (−6 dB for the CISPR bandwidths) and video bandwidth, each with `auto` |
| `rbw_filter` | filter shape where the instrument offers several (Gaussian, flat top, channel filters); not in `spectrum.v1` |
| `detector` | `peak`, `negative_peak`, `normal`, `auto_peak`, `sample`, `rms`, `average`, `quasi_peak`, `cispr_average` |
| `trace_mode` | `clear_write`, `max_hold`, `min_hold`, `average` (with `average_count`; the engine applies them to the traces of every instrument, see [trace modes](#trace-modes); the power or log scale is not in `spectrum.v1`) |
| `reference_level_dbm` | top of the display and the level the input range is set for |
| `attenuation_db`, `preamp` | RF attenuator (with `auto`) and preamplifier |
| `sweep_time_s` | with `auto` |
| `trigger` | the common trigger, its source one of `channel`, `external`, `if_power` (level), `video` (level), `line`, `time`, `software` (`frequency_mask` where a device offers it is not in `spectrum.v1`) |
| `sweep` | `continuous` (a subscription in the API) or `single` (an acquisition), which returns its trace when it is complete |
| `reference_level_offset_db` | external gain or loss (a preamplifier, an attenuator, a cable) added to every level |
| `input_impedance_ohm` | 50 or 75, where the instrument has both; the dBµV conversion uses it |
| `frequency_reference` | `internal`, `external` (with its frequency) or `gnss`, where the instrument offers them |

Settings of the `iq` capability: `center_hz`, `sample_rate_hz`, `bandwidth_hz`, `reference_level_dbm` or `gain_db`,
`trigger` and a block length (the block mode asking both is not built yet — `iq.v1` streams continuously today),
`frequency_reference`. On an SDR, `reference_level_dbm` is the
input level that reaches full scale: the driver chooses the gain stages for it and reports the total `gain_db` it set,
which is the key of the device's calibration table; setting `gain_db` instead sets the total gain, and the reference
level follows from it. The individual gain stages are device settings. One instrument is one receive channel, named in
the address (`soapy:driver=lime,serial=…,channel=1`); the driver picks the antenna port for the frequency unless the
device setting `soapy.antenna` fixes it. Settings of `s_parameters`: frequency
range, points, IF bandwidth, output power, the measured parameters, and the calibration in use.

A device that has a setting the model lacks exposes it as a **device setting** in its own namespace
(`rsa.gnss_antenna_power`); the GUI shows it, scripts can use it, and measurements never depend on it. A device setting
has a name, a label, a help text, a type (bool, integer, number, choice or text), a unit, a range or its choices, and
flags for a read-only setting and for an output. The device describes its settings itself, the client lists them and
reads and sets them by name ([API](api.md#signal-source-and-device-settings)), and the GUI builds its panel from the
descriptors. Setting one that changes the samples or the trace starts a new settings generation, so that no result mixes
the settings before and after. The simulated instruments (`sim:spectrum`, `sim:iq`) have eight: a noise figure in dB that
raises the noise floor, a switch for the tone, an integer, a choice, a text, a read-only temperature, `sim.output_on`,
which is flagged as an output and puts no power anywhere, and the read-only `sim.outputs_off_count`, how often the engine
or a close switched the simulated outputs off in the engine's process. `sim:spectrum` also offers `signal_source.v1`, a
simulated generator from 1 MHz to 6 GHz and −100 to +20 dBm whose output is `sim.output_on`.

A **scenario** describes a whole simulated instrument as JSON: `sim:scenario` is the built-in one, `sim:{...}` carries
the JSON in the address and `sim:<path>.json` reads it from a file. A scenario names the instrument's identity, its
capability instances with their limits and signals — spectrum tones and noise, IQ tones and backlog, scope channels with
their sines, a sensor's reading and cal factor, a source's ranges, device settings and actions — and its faults:
`timeout_calls` answers TIMEOUT for the first N capability calls, `disconnect_calls` unplugs the device after N calls,
`disconnect_blocks` does it after N delivered data blocks, `bad_reply_call` answers one call with a corrupt reply,
`event_call` reports a settings change of a capability instance through the host, `hang_calls` parks the first N data
calls in the driver ignoring abort until the test releases them (the watchdog's Hung), `hang_control_calls` parks the
first N settings or configure calls the same way, `mode_switch_call` raises
MODE_CHANGED and swaps the capability's ACTIVE flags to their other mode (`mode_switch_back_call` swaps them back),
`until_reopen` strikes only the first instrument opened at the address, a capability's `active` says whether the mode
starts it active, `delay_ns` makes a capability slow and
`gap_every` flags every Nth block, an IQ capability with `trigger_every` marks every Nth sample of its blocks with a
trigger, and a source or `s_parameters.v1` instance with `applied_level_offset_db` applies a level above what it was asked
for. An `s_parameters.v1` instance is a two-port DUT whose S21 and S12 are an attenuator of `loss_db` with a linear phase of
`dut_delay_s` and whose S11 and S22 are a real reflection of `return_loss_db`; it also takes `frequency_hz` (default
1 MHz to 6 GHz), `points`, `if_bandwidth_hz`, `level_dbm` (the stimulus, default −40 to 0 dBm) and `averaging_count`. The parser validates everything as untrusted input: an unknown key or a bad value refuses the open and names the
key. The built-in `sim:scenario` carries one instance of every class: a spectrum analyzer with a tone at 1 GHz, a
two-channel scope, a power sensor, a signal source and device settings with the actions `zero`, `autoset` and
`force_trigger`.

Settings of the `signal_source` capability: `frequency_hz`, `level_dbm` and `output_on`. The engine checks every level and
every switching on against the instrument's maximum output level ([interfaces](interfaces.md#safety)), and switches the
outputs off when the instrument's controller changes, its session ends, the instrument closes or the engine stops; a driver
switches them off when it opens and closes the device too.

Settings of the `waveform` capability (in `waveform.v1`, implemented in the simulator while no oscilloscope driver exists):
the sample rate of all channels at once, the record length in samples per channel and segment, the segment count
(FastFrame), the sample format, and the per-channel state — name, unit, `scale` and `offset`, the value of a raw sample
being `raw * scale + offset` — with its own entry per channel; one array of channel descriptions travels with the settings
and with every record. The trigger is the common `RfbenchTrigger` of the instrument model — shared by `spectrum.v1`,
`waveform.v1` and the block mode of `iq.v1` — naming its source (with the source's index: a channel's number), slope
(`rising`, `falling`, `either`), level in the source's unit, holdoff, position (the part of the record before the trigger
point: inside 0 to 1 it is that part, outside it — and within the limits — it is the delay after the trigger) and mode:
`auto` takes a forced record when the trigger does not come, `normal` waits, `single` waits and disarms until armed
again; a `time` trigger carries its time and period. In the block mode of `iq.v1` (not built yet) the same trigger arms
blocks and the result carries a bounded list of the samples it fired on. `arm` arms,
and `acquire` waits for the trigger and delivers the record with its time axis (`x_origin_s`, `x_increment_s`) and one
timestamp per segment. Settings of `power_sensor.v1`: the frequency (for which the sensor applies its cal factor), the
averaging count and the unit (`dBm` or `W`). A reading is one value with a timestamp, flags, unit and calibration state;
zeroing and calibrating are actions run through the instrument's device settings.

Settings of `s_parameters.v1`: the start and stop frequency, the points, the IF bandwidth, the stimulus level, the parameters
(a bit mask, `RFBENCH_S_PARAMETER(receive, drive)` for S<receive><drive>) and the average count. A sweep holds one CF32 channel
per parameter, with its start and stop frequency, reference impedance and calibration state, and the result gives the complex
values of one parameter by its bit. The stimulus puts power on a connector, so the engine holds it to the instrument's maximum
output level like a source level: a request above it is refused, an applied level above it switches the outputs off and fails
the configure, an acquire at such a level is refused, and the outputs-off rules of the `signal_source` apply to it too.

A setting or operation the model has no field for is a **device setting** in the device's own namespace. Among them the
device also lists its **actions** (type `action`, `RFBENCH_VALUE_ACTION`): operations with no value that run like
pressing a button (`run`), a zero, an autoset, a force trigger; setting one is refused. Running one changes what the
device's readings and settings say from then on and starts a new settings generation.

## Results

A result is a trace, an IQ block, an S-parameter set or a measurement value. Every result carries:

- its data with axis and unit (frequency in Hz; level in dBm, dBm/Hz, dBµV, dBµV/m, dBFS, V, or linear complex);
- the applied settings it was taken with;
- the instrument identity, the driver version and the core version;
- `level_accuracy_db`, the level accuracy the instrument specifies for these settings (from its data sheet, known to the
  driver), or the uncertainty of the user calibration table; absent when neither is known;
- the **level calibration state**: `instrument` (factory calibrated, in dBm), `user` (corrected by a user calibration
  table, named), or `relative` (dBFS, no absolute meaning);
- flags: input overload, ADC overrange, uncalibrated (the instrument's own UNCAL indication), settling not finished;
- the acquisition time (start and end) and, where the device has one, its timestamp source (GNSS, internal clock).

## Virtual spectrum analyzer

The engine turns an `iq` capability into a `spectrum` capability, so that every measurement works on an SDR or a USB
real-time analyzer as on a swept analyzer:

- a span wider than the IQ bandwidth is covered by retuning in steps and stitching the segments, keeping the flat part
  of the anti-aliasing filter and dropping the bins next to DC and the LO;
- the RBW is the −3 dB width of the FFT window's response, as on a swept analyzer; the engine chooses the FFT length
  and window from the requested RBW and reports the applied RBW and, separately, the window's equivalent noise
  bandwidth (ENBW);
- detectors work like a swept analyzer's: each display point covers several FFT bins (peak, negative peak, sample,
  RMS, average), and log averaging of noise is corrected by 2.51 dB where the user asks for a power-equivalent result;
- video bandwidth is emulated by averaging consecutive spectra; trace modes (max hold, min hold, average) are the same
  as on an analyzer;
- level correction tables (frequency, gain, temperature where the device reports it) turn dBFS into dBm and set the
  calibration state to `user`.

The engine computes it now with stitching, the RBW and the detectors, for every instrument that offers `iq` and no
`spectrum` of its own; VBW and level correction come later:

- the engine raises the sample rate when a span fits beside DC in one segment at a higher rate within the device's
  limits, also for the span at open; otherwise the rate stays as the device has it (on an SDR the profile's first rate). The usable band of a center frequency
  is the device's `usable_bandwidth_fraction` of the sample rate around it (0.8 when the device does not tell), where
  the anti-aliasing filter is flat. `center_hz` and `span_hz` are free within the device's tuning range widened by half
  the usable band at each end; a span of 0 is refused. At open the span is the usable band around the IQ center;
- a span that fits beside DC in half the usable band is one segment tuned below it (above it at the lower end of the
  tuning range), so that DC and the LO leakage lie outside the span; a wider span is split into tiles of half the usable band, each
  pair of tiles swept by two segments tuned just below and above their shared edge, so that every frequency of the span
  lies outside the DC exclusion of a segment showing it; the segments are swept upwards with one retune each and
  stitched into one trace;
- a segment drops the bins nearer to its center than 2 bins of the window plus the device's `dc_exclusion_hz`: the
  other segment of its pair shows those frequencies. After every retune and start it drops the blocks of the old
  settings and then the samples of the device's `settle_time_s` (1 ms when the device does not tell). A trace that starts
  more than 50 ms after the last read of a running stream first drains what the stream holds, so that it uses only
  samples taken after the call (`sim:iq?backlog=<s>` simulates a stream that holds up to a second);
- `rbw_hz` sets the length of the Hann window, 1.44 × the sample rate / `rbw_hz` samples, from 16 to 2²⁰; an RBW
  outside these limits is refused, and the applied `rbw_hz` is that of the whole number of samples. The automatic RBW is
  the point spacing, `span_hz / (points − 1)`. `enbw_hz` is 1.5 bins of the window. The FFT is zero-padded up to 2¹⁸ bins
  so that every point gets at least one bin;
- `points` is 64 to 65536 (1024 at open), equally spaced from `center_hz − span_hz / 2` to `center_hz + span_hz / 2`.
  Each point takes the bins within half a point of it through the detector: `peak` (the default), `negative_peak`,
  `sample` (the bin nearest the point), `rms` and `average` (both the mean power of the bins, so they read the same),
  `normal` (the peak, or at an odd point the negative peak where the bins rise and fall as noise does) and `auto_peak`
  (the peaks as the levels, the negative peaks as `negative_levels`); `quasi_peak` and `cispr_average` are refused. A
  point without a bin (in a blind spot, or with an RBW wider than the point spacing beyond the padding) is interpolated
  in dB between its neighbors;
- a segment averages the power of up to 256 FFTs of consecutive samples (fewer for FFTs beyond 2¹⁴ bins), at most
  1/30 s of them. A trace of one segment takes at least 1/30 s of samples, so that a stream delivers about 30 traces per
  second; a stitched trace takes as long as its retunes, which restart the stream on an SDR: about 35 ms per segment on
  the LimeSDR-USB (70 MHz to 3.8 GHz in 16 s) and 140 ms on the LibreSDR (70 MHz to 6 GHz in 260 s);
- levels are in dBFS, `relative`, whatever calibration the samples carry: a complex tone of the full-scale magnitude at
  a bin's frequency reads 0 dBFS, and a tone between two bins up to 1.42 dB less (the window's scalloping loss, less
  with zero padding);
- the gain and the reference level of the `iq` settings are not spectrum settings;
- a trace has the `gap` flag when samples were lost within a segment; a loss before a segment starts is in no trace. A
  stream that nobody read for 200 ms restarts at the next trace, so that a trace never shows old samples.

### Trace modes

The engine applies the trace modes to the traces of every `spectrum` instrument, those of the drivers and those computed from IQ,
so that the drivers deliver one sweep per trace (`clear_write`) and report no mode of their own. In `max_hold` and `min_hold` each
point keeps the highest or the lowest level of the sweeps since the mode was set; in `average` each point is the mean power of the
sweeps since then, and once `average_count` (1 to 1000, 10 at open) sweeps are in, a running average of that weight. The trace is
flagged `not_settled` until `average_count` sweeps are in. `negative_levels` of `auto_peak` is held or averaged the same way. A hold
or an average restarts when the mode or the count is set, and when the settings generation of the traces changes; it is the same
for every client of the instrument. A trace mode is a setting of the engine, so setting it does not start a new settings generation.
The video bandwidth has no emulation yet: `vbw_hz` is not settable on an instrument computed from IQ.

Where the device offers its own spectrum engine (the RSA's DPX and spectrum functions), the driver offers both and the
user chooses.

Noise markers, channel power and every measurement that integrates power over a trace use the ENBW of the filter that
made it: the engine's own windows, or the ratio of ENBW to RBW for each filter shape of a swept analyzer, which its
driver supplies.

## Calibration of SDR levels

An SDR is calibrated against a signal generator or a power meter: the engine steps through frequencies and gain
settings, measures a known level and stores a correction table named after the device's serial number. The table
records the reference used and the date, and a result corrected by it names the table. Calibration of a VNA is
described with the `s_parameters` capability: the instrument's own calibration first, a host-side calibration later
([roadmap](../roadmap.md)).

## Sessions and sharing

One engine runs per machine and user: starting a second one, from the GUI or from a test, connects to the running engine
instead. A test that needs isolation starts a private engine with the simulated instrument only. A lab server runs one
headless engine as a service, and every user connects with a token of their own; the controller model below decides who
changes an instrument, and every action is logged with the token that made it. Several clients can use one engine at a
time. Each instrument has one **controller**, the client allowed to change its settings, and any number of **observers**
that receive its results. A client takes control explicitly, and the current controller is told when it loses it. A
script or an agent can reserve an instrument for the length of a test.

A LAN instrument can also be reached by other engines or other software. The engine holds the instrument's own lock
while it controls it, where the protocol has one (the HiSLIP and VXI-11 locks), and reports an instrument locked by
someone else instead of fighting over it.

A local instrument that disappears (a USB cable pulled, a LAN instrument powered off) is marked disconnected; its
outputs are reported off, the engine reconnects when the device returns and reapplies the last settings before it
delivers results again.

A running acquisition can be aborted at any time: the engine sends the protocol's device clear (HiSLIP, VXI-11,
USBTMC, GPIB) or the instrument's abort command and returns the instrument to idle, so that a long EMC scan never blocks
the instrument.

## Recording and replay

A recording of traces, IQ or S-parameters replays as an instrument of the `replay` driver, with the capabilities and
applied settings it was recorded with, so that every measurement runs on it. The SCPI and serial transports can also
record a session (every command with its reply and timing), which a test replays in place of the instrument.

The LibreVNA driver records a session at the address `librevna:<serial>?record=<file>` and replays one at
`librevna:replay=<file>`, where no LibreVNA-GUI is started; the file is the same JSON Lines with the SCPI commands and
replies.

IQ recordings are stored as SigMF: `<file>.sigmf-data` holds CF32 little-endian samples, and `<file>.sigmf-meta` has
`core:sample_rate`, `core:frequency`, `core:datetime` and, in the `rfbench` namespace, the address, the applied
settings, the calibration state, the full scale, the level accuracy and the number of blocks after lost samples.

A serial driver records a session when its address ends in `?record=<file>` (`tinysa:/dev/ttyACM1?record=session.jsonl`),
and replays one at the address `tinysa:replay=<file>`. The file is JSON Lines: one object per command sent (`tx`) and per
reply received (`rx`), with the seconds since the start, and a line for a port that closed (`eof`) or a call that failed
(`error`, with the message in `data`). A replayed driver must send exactly the commands that were recorded, and the
first difference fails the call with both commands in the message; after `eof` every call fails as a device that is
gone. A hand-written `quiet` line makes one read find nothing, as a scan that is not finished.

## Device support

| Class | Examples | Connection | Capabilities |
| --- | --- | --- | --- |
| Swept spectrum analyzer | Keysight X-Series, R&S FSV/FSW/FPL/FPC/FSH, Siglent SSA/SVA, Rigol RSA/DSA, Anritsu | SCPI over LAN (raw socket, VXI-11, HiSLIP), USBTMC, GPIB | `spectrum`, `native_measurement`, often `iq`, `tracking_generator`; FSH, Siglent SVA and FieldFox also `s_parameters`; the `fsh` driver has `spectrum` |
| USB real-time analyzer | Tektronix RSA306/500A/600A, Signal Hound BB60/SM200 | vendor library | `iq`, `spectrum` (native: the vendor's DPX and spectrum functions; the `rsa` driver has the spectrum functions, DPX is to come), `tracking_generator` (RSA with option) |
| Low-cost analyzer | tinySA, tinySA Ultra | USB serial shell | `spectrum`, `signal_source` |
| SDR | RTL-SDR, HackRF, Airspy, USRP, LimeSDR, PlutoSDR and LibreSDR, SDRplay; any SoapySDR device | SoapySDR | `iq`; `signal_source` and `tracking_generator` with TX |
| VNA | LibreVNA, NanoVNA family, Copper Mountain, Siglent SVA, Keysight FieldFox | SCPI (the driver starts LibreVNA-GUI or the Copper Mountain software headless from its standard install location), USB serial | `s_parameters`; LibreVNA also `spectrum` and `signal_source` |
| Signal generator, power meter, noise source | Keysight, R&S, Siglent, Rigol generators; USB power sensors | SCPI | `signal_source`, `power_sensor`, `noise_source` |

SCPI spectrum analyzers of one family share most commands, and families copy each other's dialect. A **SCPI profile** (a
data file) maps the settings and results of each capability to commands, response parsing and rounding rules, so that a
new analyzer of a known dialect needs a profile and no code. A profile is a YAML file checked against a schema,
specified in phase 1. Behavior a profile cannot express (a sync mode, a binary block's byte order, a mode switch) goes
in a C++ driver derived from the generic SCPI driver that overrides only the commands concerned. The generic SCPI driver's
core exists ([architecture](../development/architecture.md#transport-library)): commands and queries over a raw socket or
any stream, the instrument's error queue or event status register checked after every command, completion by polling,
timeouts and aborts. The LibreVNA driver is the first driver on it; the profiles come with the
[roadmap's step 16](../roadmap.md#phase-2-breadth) and fill the dialect it already takes.

The SoapySDR driver serves every SoapySDR device with one code base. A small **Soapy profile** (data, selected by the
Soapy `driver=` key and the hardware key, [format](#soapysdr)) adds what SoapySDR cannot say: the calibration state of the samples (`instrument` for SoapyRSA,
whose full scale is the reference level set through its `REF` gain element; `relative` for an SDR without a calibration
table), how full scale maps to `reference_level_dbm`, the level accuracy, the gain stages to use first, the antenna
for each frequency range, and whether the module's enumeration disturbs an open device (the driver then skips the
module in discovery while one of its devices is open). A device without a profile works with the defaults: levels in dBFS, `relative`, gains
distributed by SoapySDR.

The order of driver work is in the [roadmap](../roadmap.md#steps).

## tinySA

The `tinysa` driver serves the tinySA Basic and Ultra families over their USB serial shell (USB ID 0483:5740 and a product name starting with `tinySA`, 115200
baud), as `tinysa:<device file>`. It offers `spectrum`: frequency range, points (2 up to 290 on the Basic, 450 on the
Ultra), RBW from the device's own set (with `auto`) and attenuation in whole decibels (with `auto`); a trace is one
`scan`. The model, the limits and the RBW set come from the firmware's version string and the first line of `info`.
Levels are dBm with the instrument's calibration, and the level accuracy is not specified. The firmware does not tell the shape of
its RBW filters; the driver gives the ratio of ENBW to RBW of a Gaussian filter, 1.065. It never opens a serial port
that does not have the tinySA's USB IDs and product name, and discovery opens none. Reading the settings back
(`configure` without fields) asks the device nothing and leaves a running scan alone. A scan with a low RBW takes
minutes, and the device answers nothing until it ends: an abort ends the call at once, and the next `acquire` waits for
the end of the abandoned scan within its own timeout (it returns a timeout and goes on waiting at the next call). The
firmware prints a level of -100 dBm as `-:.000000e+01`, and the driver reads it as -100.

Its device settings are `tinysa.lna` (the Ultra's low noise amplifier: on lowers the displayed noise floor by about 3.6 dB at
100 MHz), `tinysa.spur_removal` (`off`, `on` or `auto`) and the read-only `tinysa.battery_mv`. The shell does not report
the first two, so the driver sends `lna off` and `spur auto` when one of them is first read and keeps the last value it
sent; reading the battery or setting anything gives up a scan that runs, like a change of the spectrum settings.

Its `signal_source.v1` is the generator's low output mode, which excludes the analyzer: a configure of either capability
switches the mode and reports it, and the functions of the inactive mode refuse everything but their limits. At open the
driver sends `output off`, `mode low input`, `rbw auto` and `resume`, so the device is the analyzer with its output off whatever was
left before; closing the device, `outputs_off` and every entry into the analyzer mode switch the output off first, and
the generator mode starts at the model's lowest level. `sweep cw` sets the frequency and `level` the level, which the
driver refuses outside the model's range instead of letting the firmware clamp it (the Ultra: 0.1 to 900 MHz at −115 to
−19 dBm, the Basic up to 350 MHz at −76 to −7 dBm). The output goes on after the frequency and the level, and a request
that fails leaves it off; the applied frequency is the one sent, rounded to 1 Hz, and the applied level the one sent,
rounded to 0.1 dB.

## SoapySDR

The `soapy` driver serves every device of every installed SoapySDR module as `soapy:<the device's SoapySDR
arguments>[,channel=<n>]`. Discovery lists what SoapySDR enumerates, addressed by the driver and the arguments that
identify the device: its serial number, else its URI, else every argument but the label
(`soapy:driver=lime,serial=0009070602503135`, `soapy:driver=plutosdr,uri=ip:libre.local`). `channel` picks the receive
channel, 0 when left out. A device that SoapyRemote serves and that is also found directly (the same driver and serial
number) is listed once; a device reached two ways (the LibreSDR over USB and over Ethernet) is listed twice and is opened
through one address at a time.

It offers `iq.v1`: center frequency, sample rate, analog bandwidth and total gain within the ranges the device reports,
in CF32. A device in the `relative` state has no reference level. Setting the sample rate sets the bandwidth to the same
value within the device's range, unless the request sets the bandwidth too, and automatic gain is off from the open on.
Every change of settings restarts a running stream, so that no block holds samples of two settings. Samples lost to an
overflow flag the next block with a gap, and where the device timestamps its samples, `first_sample` jumps by the
samples lost; a block's time is the host's.

A device with a transmit channel of the same number also offers `signal_source.v1`; a device without one offers no
source. The tone is generated in the driver: complex samples of half amplitude, −6.02 dB from full scale so that the DAC
and its filters stay linear, with one period per eight samples, so the tone lies at an eighth of the sample rate beside
the local oscillator and neither the LO's leakage nor the IQ image (a quarter of the rate away) falls on it. The driver
sets the transmit rate to the receive rate and picks the LO's side so that it stays within the device's transmit range;
the set frequency is the tone's. The transmit stream exists only while the output is on: opening leaves the output off,
and `outputs_off` and closing stop the stream and leave the transmit gain at its lowest. No transmit setting is written
while the output is off — a configure there only keeps the frequency and the level, and switching on sets the gain
first, then the rate, the LO and the profile's transmit port, and starts the writer. The level is in dBm only through
the profile's `tx_full_scale_dbm`: at gain g the tone plays at `tx_full_scale_dbm + g − g_max − 6.02 dB`, and the gain
range the device reports bounds the level range. Without that fact the source has frequency and output only, its level
is relative and unknown, its settings and limits leave `level_dbm` out, and a client cannot switch it on because the
engine cannot check what power would leave the connector.

Its device settings come from what the device reports for the receive channel: `soapy.gain_db` (the total gain) and
`soapy.gain_<stage>_db` for each gain stage that `listGains` names, `soapy.antenna` (a choice among `listAntennas`),
`soapy.gain_auto` when the device has an automatic gain mode, `soapy.dc_offset_auto` when it has an automatic DC offset
mode, and the settings of the SoapySDR module: the device's `soapy.<key>` and the receive channel's `soapy.rx.<key>`. A
SoapySDR setting is a bool, an integer or a number by its type, a choice when it lists options, else a text, and its
read-back is what `readSetting` returns. Each is changed with the stream stopped and started again. The profile's gain
and antenna are only the values set at open: the profile picks the antenna for the center frequency until a client sets
`soapy.antenna`, which a retune then keeps. Nothing of the transmit direction is listed.

A Soapy profile is the JSON file `soapysdr_profiles/<driver>.json` next to the plugin's module, all members optional:

| Member | Meaning |
| --- | --- |
| `vendor` | the vendor's name; SoapySDR's driver key without it |
| `sample_rates_hz` | the preferred sample rates; the first is set at open |
| `gain_db` | the total gain set at open |
| `antennas` | the receive port by center frequency: objects of `min_hz`, `max_hz` (excluded) and `antenna`; a port the device does not list is skipped |
| `dc_offset_auto` | the device's automatic DC offset correction, set at open |
| `calibration` | `relative` (the default) or `instrument` |
| `full_scale` | the CF32 sample magnitude of 0 dBFS, 1 without it |
| `level_accuracy_db` | the level accuracy, unknown without it |
| `hidden_settings` | SoapySDR setting keys (device or receive channel) that the driver does not list and refuses as unknown, for settings that take file paths |
| `usable_bandwidth_fraction` | the part of the sample rate around the center where the response is flat, above 0 and up to 1; the [virtual spectrum analyzer](#virtual-spectrum-analyzer) takes 0.8 without it |
| `dc_exclusion_hz` | how far from the center the device's own DC and LO spurs reach; 0 without it |
| `settle_time_s` | how long the samples after a retune or a start are unreliable; the virtual spectrum analyzer drops 1 ms without it |
| `stream_latency_s` | how long a sample waits in the driver and USB before the host reads it; the block times count it, 0 without it |
| `tx_full_scale_dbm` | the level a full-scale tone plays at the highest transmit gain; the transmit level is unknown and refuses a setting without it |
| `tx_antennas` | the transmit port by center frequency, like `antennas`; a port the device does not list is skipped |
| `hardware` | an object per Soapy hardware key (`LimeSDR-USB`) whose members replace those above for that hardware |

A profile with a member the driver does not know is invalid: the driver logs why and opens the device as one without a
profile, with SoapySDR's sample rate (2 MS/s when the device has none), gain and antenna, tuned to 100 MHz when the device
is not tuned. The plugin comes with the profiles of `lime` (10 MS/s, 30 dB, the LimeSDR-USB's wideband port LNAW, which covers its whole range with one antenna; a client sets `soapy.antenna` for another cabling)
and `plutosdr` (4 MS/s, 40 dB), both with a usable band of 0.8 and spurs within 15 kHz of DC, and the Lime's with 2 ms
of settling (its samples change level about 0.6 ms after a start), a transmit full scale of 10 dBm and `BAND1` below
2 GHz and `BAND2` above as its transmit ports; the Pluto's transmit full scale is 7 dBm and its stream latency 0.15 s. The Lime profile hides
`SAVE_CONFIG` and `LOAD_CONFIG`, which read and write a file named by the client. The driver sets the profile's antenna on a retune only
when another one is set, since setting it again makes LimeSuite recalibrate at the next start, 140 ms.

## LibreVNA

The `librevna` driver serves the LibreVNA (USB 1209:4121) through LibreVNA-GUI, as `librevna:<serial number>`. Discovery
lists every LibreVNA on USB, from sysfs without opening it, when LibreVNA-GUI is installed: on the `PATH`, in
`~/.local/bin`, `/usr/local/bin`, `/usr/bin` or `/opt/LibreVNA-GUI`. Opening starts LibreVNA-GUI headless (`--no-gui`)
as a SCPI server on a free loopback port, only for that device, with a configuration of its own in a temporary folder,
so that the user's LibreVNA-GUI settings stay untouched; closing stops it and removes the folder, and it ends with the
engine. A LibreVNA that another program uses fails with `in_use`.

The device has two modes that exclude each other: `spectrum.v1` is the GUI's spectrum analyzer and `signal_source.v1`
its generator on port 1; the VNA mode, which transmits from both ports, is never entered, and the tracking generator stays
off. At open the driver switches the generator off and enters the analyzer before it connects the device, so it is in a
known state whatever was left before. A configure of the other capability switches the mode and reports it; the
generator's output goes off before every switch, so it is off in the analyzer mode and stays off when the generator mode
comes back.

- `spectrum.v1`: center and span (1 kHz to the device's range, 0 to 6 GHz), the RBW from the device's range (13 Hz to
  111.5 kHz on the LibreVNA 1 Rev.B; no automatic RBW) and the detectors peak, negative peak, normal, sample and average.
  A trace is one single sweep of 1001 points of port 1, started and then polled until it is finished, which takes about
  5 s over 2 MHz and 18 s over 100 MHz; levels are dBm with the instrument's calibration, its accuracy is not specified.
- `signal_source.v1`: the frequency within the device's range and the level within its range (−40 to 0 dBm on the
  LibreVNA 1 Rev.B), which the driver refuses outside instead of letting the GUI clamp it. The output goes on after the
  frequency and the level are set; the applied frequency is the one sent, rounded to 1 Hz, since the GUI reads it back with
  6 digits only, and the applied level is the one sent, rounded to 0.01 dB.

## FSH

The `fsh` driver serves the R&S FSH4, FSH8, FSH13 and FSH20 over SCPI on TCP port 5555, as `fsh:<host>[:<port>]`, on the
LAN or over USB, where the FSH is a network device (RNDIS) at 172.16.10.10. Discovery lists an FSH on USB (vendor
0aad); one on the LAN is opened by its address. Opening checks `*IDN?`, reads the installed options with `*OPT?` into
the identity, and enters the spectrum analyzer mode in single sweeps, so a tracking generator left running by another mode
stops; that switch takes about 15 s. A session is recorded at `fsh:<host>?record=<file>` and replayed at
`fsh:replay=<file>`.

- `spectrum.v1`: every setting the analyzer has: center and span (0 for the time domain, else 10 Hz up to the model's
  range, 20 GHz on the FSH20), 631 points, the RBW (1 Hz to 3 MHz in 1-3 steps, 200 kHz and 5 MHz) and the VBW (1 Hz to
  3 MHz in 1-3 steps), each also automatic, the detectors auto peak, peak, negative peak, sample and RMS, clear write, max
  hold, min hold and average over 1 to 999 sweeps, the reference level (−120 to 30 dBm) and its offset, the attenuation
  (0 to 40 dB in 5 dB steps, or coupled to the reference level), the preamplifier, the sweep time (69 ms to 1000 s, or
  automatic), a free-running sweep or the external trigger's rising or falling edge, 50 or 75 Ω, and the internal or an
  external 10 MHz reference. A value between the FSH's steps is refused rather than rounded. A trace is one single
  measurement, of the sweep count's sweeps in the hold and average modes, started with `*OPC` and polled through `*ESR?`;
  the trace of the auto peak detector holds its positive peaks only. The FSH's UNCAL, questionable temperature and IF overload indications become the
  trace's `uncalibrated` and `overload` flags; levels are dBm with the instrument's calibration.
- `device_settings.v1`, in every mode: `fsh.power_source` (`mains` or `battery`) and `fsh.battery_percent`, NaN when the
  FSH reports no level, as on its power supply; both are read-only.
- `s_parameters.v1`, with the vector network analyzer option K42: S12 (the tracking generator on port 2 into the RF input,
  port 1) and S22 (the reflection at port 2), the only parameters the FSH measures, over 631 points from 100 kHz to 8 GHz
  (the model's range below that), the IF bandwidth (10 Hz to 3 MHz in 1-3 steps and 200 kHz), the stimulus level (−40 to
  0 dBm in 1 dB steps, under the engine's output limit) and the average over 1 to 999 sweeps. A configure enters the
  network analyzer mode (about 5 s) with the generator at −40 dBm until its own level is set, and a `spectrum.v1` configure, `outputs_off` and the close leave it with the generator
  at −40 dBm (about 15 s); there is no CW output, so the FSH offers no `signal_source.v1`. A sweep measures the parameters
  one after the other, as magnitude and phase, into complex values; its phase is the FSH's, relative to the reference plane
  of its calibration. The calibration is the user's when the FSH has one, else the factory's, and a sweep the FSH
  reports as interpolated or uncalibrated (`CAL:STAT?` other than NORM) is `uncalibrated`.

## RSA

The `rsa` driver serves the Tektronix RSA500A analyzers (tested on an RSA507A with the tracking generator and the GNSS receiver) through the vendor
library RSA_API, as `rsa:<serial number>`. The library, `libRSA_API.so` with `libcyusb_shared.so` (version 1.0.0014 is tested), is found on the
library path or in `/usr/local/lib`, or at the path in `RFBENCH_RSA_API_LIBRARY`; it is loaded by discovery and by open, never when the plugin
loads. Without it discovery lists nothing and logs why once, and open fails with `unsupported` naming the reason; version 2.0.0096, which delivers
every IQ block twice, is refused. The library takes one connection per process, so a second open fails with `in_use` and discovery lists an open
analyzer from memory instead of searching. Connecting takes about 4 s (7 s the first time in a process) and disconnecting 4 s, and the library can
hang and ignore SIGTERM. Opening presets the configuration and switches the tracking generator and the GNSS antenna power off; closing and
`outputs_off` switch both off, and closing selects the internal reference again. The driver never runs `ALIGN_RunAlignment`, which on Linux shifts
every level by several dB until the USB cable is replugged.

The spectrum and the IQ stream exclude each other (the library fails when both run), so the instrument has two modes. A configure of the capability
that is not active switches the mode and reports it, as the LibreVNA's does; the tracking generator and the device settings work in both. A setting
of the analyzer needs the library stopped, so the driver stops the acquisition for it and starts a running IQ stream again, in a new settings
generation. The calibration of every result is `instrument` when `ALIGN_GetAlignmentNeeded` says no alignment is needed and `relative` when it says
one is, which is the state of an analyzer that was never aligned on Linux; the accuracy is not specified.

- `spectrum.v1`: the library's own spectrum measurement. Center frequency over the analyzer's range (9 kHz to 7.5 GHz on the RSA507A), span from
  1 kHz to the library's 7.5 GHz, an odd number of points from 801 to 64001, RBW from 10 Hz to 10 MHz (the applied RBW is the library's actual one;
  no automatic RBW), VBW (automatic is off), reference level −130 to +30 dBm, and the detectors peak, negative peak, sample, RMS and auto peak
  (the first two traces of the library: peaks in the first channel, negative peaks in the second). The engine applies the trace modes. Levels are dBm;
  a trace's start is the timestamp of its first sample in the library's reference time, its end the reference time when it was read. One acquisition
  of the library covers 40 MHz and takes milliseconds (5 ms for 40 MHz); for a wider span the library steps through the range itself, which takes about
  1 s for 100 MHz, 3 s for 1 GHz and 8 s for 3 GHz, so the engine has nothing to stitch. A timeout leaves the acquisition running for the next call.
- `iq.v1`: CF32, the center frequency, the sample rate 56 MS/s / 2^N (N from 0 to 12; a request is rounded to the nearest and reported), the bandwidth,
  which is 5/7 of it, and the reference level. A block of the library is 65536 pairs from 7 MS/s up, about 9 ms below, and a read hands out as many of
  its samples as the buffer takes. The samples are peak volts into 50 ohm: `full_scale`, the magnitude of a tone at the reference level, is
  sqrt(2 · 50 Ω · P), so the levels in dBFS plus the reference level are dBm, within 0.2 dB of the spectrum's power over the same band. The library gives
  an IQ block a timestamp counter value (112 MHz) and the driver turns it into UTC with the library's reference time; the source is `instrument`
  for the system or a user reference time and `gnss` when the reference time follows GNSS. A lost block flags the next one with a gap and
  `first_sample` jumps by the samples lost; 56 MS/s is at the limit of USB 3, so a gap there is possible.
- `signal_source.v1`: the tracking generator, a carrier at the center frequency of the analyzer, so it has no frequency of its own (it reports the
  center frequency, and a request for one fails with `unsupported`). The level is −43 to −3 dBm, which the driver refuses outside instead of letting
  the library clamp it. The library takes a level only while the generator is on, so a level asked for while it is off is kept, and switching on sets
  the output first and then the level, taking the output off again when the level fails; the output cannot go on at a level nobody gave. The generator
  is an output of the engine's safety limit and stays off in every test.
- `device_settings.v1`: `rsa.preamp` (about 20 dB lower noise floor, down to a reference level of −50 dBm), `rsa.attenuation_auto`,
  `rsa.attenuation_db` (0 to 51 dB; refused while the automatic attenuator is on), `rsa.frequency_reference` (`internal`, `external`, and `gnss` when the
  receiver is installed; a source without a signal fails and the analyzer keeps the one it had), `rsa.window` (the spectrum's window: `kaiser`,
  `mil_6db`, `blackman_harris`, `rectangle`, `flat_top`, `hann`), `rsa.gnss_antenna_power` (flagged as an output; the receiver is enabled for it and
  disabled with it), and the read-only `rsa.over_temperature`, `rsa.warmed_up` and `rsa.alignment_needed`; the library reports no temperature in degrees.

DPX, IQ blocks with triggers, audio and the IF stream are not offered yet.

## Discovery

The engine lists instruments it can reach without configuration: LXI and mDNS on the LAN, USBTMC and known USB serial
devices (tinySA, NanoVNA), SoapySDR enumeration, and vendor libraries' own search. A device it cannot discover (a raw
socket on a fixed address, GPIB) is added by its address once and remembered.

USB access needs no manual step: on Linux the package installs udev rules for the supported devices; on Windows, USB
serial devices use the system's driver, and USBTMC devices use the driver of an installed VISA or, for a device that has
no driver bound, the WinUSB binding that the installer sets up from a signed driver package; a driver already bound to a
device is never replaced.
