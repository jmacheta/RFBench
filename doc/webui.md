# Using the web UI

The page shows only what the open device can do: a control that is not there is something the device lacks.

## Devices page

It lists what is found and what is open. *Open* connects to a device; every page connected to a device controls it, and two
pages see each other's changes. *Close* ends your use; if others use it too, it stays open and *Close for everyone* closes
it. Type an address into the field for a device that is not found. IQ recordings of the server are listed below, with
download and delete.

A link `#/device/<address>` opens the screen of one device.

## Device card

The card on the left sets up the device. «  collapses it, and its width can be dragged. Several cards can be open.

- **Run/Stop** and **Single** (Alt+R, Alt+S act on the device of the focused tile).
- **Preset** puts the device back to its start settings, after asking if an output is on. It also drops your markers,
  extra traces, memories, limits and measurements for this device; transducers, fixtures and the level offset stay.
- **Auto set** finds the strongest signal and sets frequency and level for it. On a network analyzer it only clears
  markers and scales, so the calibration stays.
- **Mode**, where the device has several, decides what the sections below hold.
- **Sections** show their current values in their header. *More (n)* opens the rarely used settings.

Red chips show faults, others show that an output is on or that the data is calibrated.

### Entering values

- Type a number with a unit prefix: `100M`, `1.1g`, `433.92 M`, `1e6`. `M` is mega; `m` is mega in a Hz field and milli
  elsewhere. A comma or a point both work. A bare number is in the unit shown.
- Arrows and the mouse wheel step a value; with Shift ten times more.
- Press Enter or leave the field to send it. The line below tells what the device made of it: *limited to 6 GHz
  (maximum)*, *adjusted to 3 kHz* or *not accepted* with the reason.

The number on screen is always what the device reported back, not what you typed.

## Tiles and tabs

Tiles share the screen; each shows one view of one device. Tabs hold sets of tiles.

- Drag a tile's bar to move it (on a side to split, in the middle to group), drag the dividers to resize, Alt+M to
  maximize, Alt+G for the move menu.
- The **Layout** menu has presets, a default per kind of device, and reset. **Settings** switches light, dark or automatic,
  and exports or imports the layout.
- The tile's tool row picks the device, the data (spectrum, IQ or S-parameter) and the view.
- A tab is kept over a reload, not over a new window or a restart of the server.

| Data | Views |
| --- | --- |
| Spectrum | trace, waterfall, phase noise, marker trend |
| Persistence and spectrogram (devices with DPX) | persistence, spectrogram |
| Zero span | level against time |
| IQ | spectrum, waterfall, I/Q, amplitude, frequency and phase against time, constellation, CCDF, demodulation |
| S-parameters | log magnitude, phase, group delay, VSWR, return loss, Smith, polar, time domain |
| Readings (receiver) | level meter and level over time |
| A test run | live spectrum or the result (*Live* and *Result* in the tile) |

## Plots

- Drag to zoom the frequency axis. *Reset zoom* undoes it; *Sweep this range* sends it to the device.
- A click on a value axis sets minimum and maximum, fit once or automatic; wheel and drag zoom and move it. The axes do not
  jump from sweep to sweep. A triangle marks data outside.
- A click focuses a tile and selects a marker; only a drag moves it. The cursor shows the value of each trace.
- Right click (or the context-menu key) on a plot or a marker lists what applies there: add marker, delta, center here,
  set start or stop here, marker to center or reference level, peak left or right, remove.
- A frequency axis can be linear or logarithmic (in the tile's menu).
- On Smith and polar charts the cursor reads impedance, magnitude and angle, or the equivalent L or C.

Keys on a focused plot:

| Key | Action |
| --- | --- |
| arrows left, right | move the active marker (Shift: faster) |
| arrows up, down | new marker at the next peak right or left of the active one, and makes it active |
| `p`, `n` | new marker at the peak, at the centre |
| `c` | marker to center |
| Delete | remove the marker |

Tiles show **OVLD** (overload), **INPUT** and **INPUT MAX** (level near or above the input limit), **PASS**, **FAIL** or
**NOT EVALUATED** for limits, and **PARTIAL** or **GAP** for incomplete data.

## Traces and markers

The Traces section lists every line on the plots with a switch. Open one to set mode, math, offset and smoothing;
*Add trace* and *Store memory* make more. The Markers section adds markers, sets the peak excursion and tracks a signal
(*Signal track* keeps it in the middle). *Display line* draws a level across the plot. See
[Measurements](measurements.md) for what each gives.

Measurements, limit lines, ripple and transducers are in the Measure section, standard tests in Standards. They are
yours: another page on the same device does not see them. They come back when you reload, not after a restart of the server.

## Export

**Export** in the top bar opens a dialog for a PNG picture: which plots and traces, with settings, markers, limits, a title
and a note, the size and the colors. The picture says what it was measured with. The same dialog can copy it.

A tile's **Export** gives CSV, Touchstone (`.s1p` for one reflection, `.s2p` for all four S-parameters) or PNG of that
view. CSV and Touchstone files carry the settings as comments.

## Recording IQ

The Record section of a device with IQ records to the server until you stop it or it reaches the limit in seconds or MB
(10 s if you give none). Recordings can be played back like a device, see [Devices](devices.md#iq-recordings).

## If the connection drops

A banner offers *Reconnect*; the last data stays, greyed, and can still be exported. After a restart of the server, connect
again.
