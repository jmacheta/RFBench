# Web UI

The web UI is a browser application in `webui/`, served by `rfb serve`. It talks to the server only through
[the protocol](protocol.md) and knows nothing about particular devices: it renders whatever schema a device sends.

## Stack and build

- Svelte 5 with TypeScript, built by Vite; plots with uPlot (canvas); Vitest for units, Playwright with headless Chromium
  end to end against `rfb serve` and the sim plugin.
- `npm ci` installs what `webui/package-lock.json` names. `option(RFBENCH_WEBUI "Build the web UI with Node.js" ON)`; the
  asan, tsan, coverage and fuzz presets set it `OFF`.
- With npm and Node ≥ 22, the CMake target `rfbench_webui` (part of `ALL`) builds into
  `${CMAKE_BINARY_DIR}/$<CONFIG>/webui`; without them it copies `webui/placeholder/index.html` there and warns.
- CTest runs Vitest as `rfbench_webui_unit` (label `webui`) and Playwright as `rfbench_webui_e2e` (label `webui_e2e`,
  when `npx playwright --version` succeeds; `npx playwright install chromium` once). It passes `RFBENCH_RFB` and
  `RFBENCH_WEBUI_DIR`. The shared server listens on port 18080; specs with a server of their own take fixed ports between
  18180 and 19300. `RFBENCH_PORT` moves all of them, so runs at the same time set it at least 1000 apart.

## Screens

Every page connected to a device controls it; two pages see each other's changes.

- **Top bar** (`src/TabBar.svelte`), the same on every screen: **Devices**, the workspace tabs and **+**; at the right the **Layout** menu (presets, saved default of
  the kind, reset), **Export** and **Settings** (colour scheme auto, light or dark; export and import of the layout). The scheme
  follows `prefers-color-scheme` until chosen, is kept in `localStorage`, and `?scheme=` overrides it for one page load.
- **Links**: `#/device/<address>` (or a session id) is a device's screen. A closed device's link shows its tiles with
  **Open**, or, without a layout, a page with **Open**. The browser's tab is named by the focused device and its band.
- **Device panel**: docked left of the plots, never over them. **«** collapses it to a strip, **»** shows it again; its
  width is dragged or moved with the arrow keys on its divider (double click: the initial width). Width, state and
  folded cards are kept.
- **Tiles**: the rest of the page ([Workspace](#workspace-and-tiles)).

### Devices page

One list of what discovery finds and what is open beyond that: display name (`label` plus the last six characters of
the `serial`), address and the state where it is open or in use. **Open** opens a device and goes to it, **Show** goes to
an open one, **Close** ends this page's use of it; when other clients use it too, it stays open, the row says how many, and
**Close for everyone** closes it. A device found twice (network and USB) says so. The address field at the top opens what
discovery cannot list. A refused open stays shown until the next one; a device the server closed is named with the reason.
Discovery runs only while the page is shown, one `devices.discover` at a time, `discover_interval_ms` after the last
ended (`lib/discovery.ts`); the last list is shown at once on return. A **Recordings** table lists the server's IQ
recordings, if there are any, with Open, the data and metadata downloads and Delete (confirmed first).

### Device card

One card per open device, the focused tile's ringed; several can be open, the others folded to one line with name, state
and Run/Stop. From top to bottom:

- The first line, alike for every device: name, run state (continuous, stopped, streaming, not responding) and Refresh,
  which reads all values anew.
- **Run/Stop**, the one primary button, and **Single**, where the schema has the tags `spectrum.continuous` and
  `spectrum.single_sweep` (Alt+R and Alt+S act on the focused tile's device). Single stops a continuous sweep first.
  **Preset** runs `device.preset`, after a confirmation when an output is on, and drops the page's markers, added traces,
  math, memories, limits, measurements, zoom and scales of the device; corrections (transducers, port extension, fixtures) stay.
  **Auto set** runs `device.autoset`, then replaces the markers by one on the peak found and drops zoom and scales; traces
  and memories stay. For a network analyzer it drops markers, zoom and scales only: another sweep would void the calibration. A stopped device keeps its last frames.
- The **mode** (`device.mode`), always in sight: it decides what the sections hold.
- State chips: output on, correction state, position fix.
- The status strip while there is something to say: busy countdown, writes waiting over 300 ms, running operations with
  Cancel, the outcome of the last one. A `bytes` result downloads as a file.
- **Sections**, one list in a fixed order, each with its current values in the header: Calibration (opens the
  [dialog](#calibration)), Receiver, Frequency, Input, Bandwidth, Amplitude, Sweep, Trigger, Position, Setup, Traces, Markers,
  Peaks, Measure, Standards, Generator, Record. **Traces of** above Traces, on a device with several trace streams, picks the one these
  three work on; it follows the focused tile. A section appears only for a schema that fills it. Any number stay open; Escape closes
  the one opened last.
- The device log, when the device wrote one.

A device with nothing to plot (a calibration module) has the same card and opens no tile; the tab that is there stays. A
tile whose device changes into such a mode (a generator) holds a note that the controls are in the panel. More than two
read-only tables of one group share a selector; picking one reads it from the device.

#### Sections

- A parameter's place is its schema group when the group's id names a section, else its tag (`lib/groups.ts`); an
  `auto_of` switch goes with its target; a generator level without an output switch (a VNA's stimulus) is in Amplitude;
  the rest is Setup. What the card's own buttons and rows do (Run/Stop, Single, Preset, Calibration) is not repeated. Actions are buttons in their section; a `prompt` is confirmed
  first.
- **Level offset**, in Amplitude, on a spectrum or zero span stream: the device's `ref_level.offset` where its schema
  has it, else layer 2's `level_offset` (−200 to 200 dB). Layer 2's moves the level axis with the levels, → Ref level
  writes the level without it, and the header, the trace line under the plot and the PNG name it.
- A header says the values alone, the most important first ("88 – 108 MHz", "RX1, LNAP", "ref −20 dBm, att 10 dB");
  a value that does not fit is left out whole (`lib/summary.ts`). Read-only values do not fill a header, except the IQ
  centre and rate of a playback.
- The Traces header names the traces shown, with the mode where it is not clear/write.
- A group of read-only values with a `device.fault` flag among them is one line, "Status ok" or the faults, that opens.
  An active fault is also a red chip at the top of the card.
- A sub-heading (a schema group, Transducers for `correction.transducer`) shows only where a section has at least two.
  More than two read-only tables of a group are one table with a selector.
- **More (n)**: the parameters the schema marks `advanced` ([device model](device_model.md#3-schema)), closed until
  opened and then remembered per section. Closed or open, its line names those that differ from their `default_value`.
- A parameter out of force (`applies_when`) is hidden.
- **Record**, for an `iq` stream unless both `iq.center` and `iq.sample_rate` are read-only (a playback): what would
  be recorded ("2 channels, 2 x 10 MS/s, 160 MB/s"), off with a limit in seconds or MB, or the progress and Stop; its header says `off` or the time and size so far.

#### Fields

Rows of every section share one grid, label, value box, unit column (`src/Parameter.svelte`), and numbers read with a
decimal point and the minus U+2212 everywhere, whatever the locale; a number that rounds to zero has no minus
(`lib/format.ts`):

- a field shows its whole value: 6 digits, and every hertz of a frequency;
- a measured frequency or time has the decimals its point spacing carries, always as many (`100.68 MHz`), the ends of a
  window as many as tell a thousandth of it apart;
- a measured level has one decimal, a ratio in `dB` two; other read-only numbers have 4 digits.

- `boolean` switch; `integer` and `real` text field, with a slider where the unit is `dB`, `dBm` or `dBFS` and the
  parameter is writable (not the display range); `choice` select; `text` field; `table` cells (a write sends
  the whole table; **+ Add** copies the last row; **Read** while it has none; a cell reads with its column's unit, one with options is a `select`; a writable table of more than five columns stands on its side); read-only values as text.
- Input takes an SI prefix, a decimal comma or point and the parameter's unit: `100M`, `1.1g`, `433.92 M`, `1e6`. `M`
  is mega; `m` is mega in a `Hz` field and milli elsewhere; `dB` units take no prefix. A bare number is in the unit
  shown. Text that is no quantity says why, sends nothing and gives way to the value on leaving the field. `Hz` and `s`
  show the shortest exact representation.
- In every number field of the page (`number_field.ts`) a click selects the value, and the arrows and the wheel step it:
  a list of values by one entry, decibels and whole numbers by 1, others in their second digit, with Shift ten times.
- A value is sent on Enter or on leaving the field and shows as pending until answered. What the device made of it
  stands below: `limited to 6 GHz (maximum)`, `adjusted to 3 kHz` or `not accepted` with the plugin's message. An entry
  off an `allowed` list snaps to the nearest. The notice goes when the device moves the value on.
- While an `auto_of` switch is on, its target's box is read-only and shows the device's value.

### Workspace and tiles

Tabs hold a split tree of tiles (`lib/layout.ts`), kept in `sessionStorage` by device address and exported as
versioned JSON: the tabs survive a reload, but not a new window or a server restart (`run` of `hello`). The saved
defaults are in `localStorage`. A tab starts with the saved default of the device's kind, else one plot for a spectrum and four for S-parameters.
Dividers drag and move with the arrows. A tile moves by dragging its bar (side: split, middle: group), or from the menu
of its grip (Alt+G); tabs reorder the same way; Alt+M maximizes. A grid too small for its tiles scrolls.

A tile has one tool row: grip, device (its colour and the list of open devices and of those found but not open, which picking one opens; its short name when tiles of several devices are shown), data (spectrum or IQ, where both exist) or S-parameter, the views that fit it, state badges, the view's controls,
**Export** (CSV, Touchstone, PNG) and **⋯** (split, maximize, close, overlay or split traces, provenance). A narrow tile
has the export entries and the Smith chart's readout choice in ⋯; from about two plots side by side the row is one line. With two or more tiles the focused one is framed. A device that is not open shows **Open**.

**Export** in the top bar, or **PNG…** of a tile, opens `ExportDialog`: which plots of all tabs and which traces, the contents (settings, trace table,
markers, measurements and limits, a title, a note), width, resolution, plot shape, plots in a row and colours, over a preview, which is the picture
that is saved or copied. The choices of the page are kept in the browser (`lib/export_settings.ts`). While it is open the tiles of the other tabs are
mounted off screen. The page (`lib/picture.ts`) has a section per device and stream with its name, time (UTC), settings, plots, traces, markers,
measurement and limits; its unit is 0.2 mm, so texts keep their size at every width and resolution, and the PNG carries its resolution. A
view gives its part through `TileTools.picture`; it draws its plot a second time off screen (`lib/picture_plot.ts`) with
the code that draws the screen, whose sizes follow `pixelRatio` and `pictureScale`. A new view must give one too, with
its shape on screen; what the user left out is asked with `isLeftOut`. The
settings are the frame's provenance through the schema, so a new parameter needs no change here. CSV and Touchstone
(`lib/export.ts`) carry the same facts as comments.

When a device's views change (a mode switch), its tiles become those arranged for that mode before, else the mode's
start layout; other devices' tiles stay. A plot without a sweep of the current settings says why after a second.

A device has one colour (`colorOf` in `lib/workspace_store.ts`), given when the browser first sees it, on its card and
its tiles.

**Lost connection**: a banner with **Reconnect**; the last data stays, greyed and inert, exports keep working. The page
asks for the server every 2 s and starts over by itself when the device on screen is still open; after a server restart it
is not, so the data stays until the user reconnects. After 5 s
of silence the page asks `devices.list`; 15 s later the connection counts as lost.

## Plots

- The colours, sizes and the font come from the custom properties of `src/styles.css`; canvases take the font from
  `plot_font` and uPlot's axes from `axisStyle` (`lib/plot.ts`), which names an axis by what it shows: `Frequency (MHz)`.
- One channel per line (other complex channels as magnitude in dB); frames older than the last write are greyed; a plot
  redraws at most once per animation frame with the newest frame. A drag zooms the x axis; a zoomed plot carries
  **Reset zoom** and, on a frequency axis of a device with a writable start and stop, **Sweep this range**, which writes
  the zoomed range and ends the zoom. A double click does nothing.
- **Mouse**: a click focuses the tile and, on a marker, selects it; it never places or moves one. A drag from a marker
  moves it.
- **Badges** (`lib/badges.ts`): `OVLD`, `INPUT` and `INPUT MAX` (held 1 s), `PASS`/`FAIL`/`NOT EVALUATED` for limit
  lines and ripple, `GATED`, `PARTIAL`, `GAP`.
- **Cursor** (`lib/cursor_tags.ts`): the ends of its two lines carry the values of the axes, and beside the vertical one stands each trace's value there. A right click on a marker's
  row in the readout corner opens that marker's menu, also for one outside the span.
- **Value axes** (`lib/axis.ts`) do not move from sweep to sweep. `spectrum.ref_level` and `spectrum.display_range` set
  the level axis; every other one is fitted to the first complete sweep of what it shows and held. A click on an axis
  opens Min, Max, Set, Fit once, Auto and Reset; a right click lists Set, Fit once and Reset; wheel and drag zoom and move; a tile's **Autoscale** fits every sweep.
  Data outside is marked with a triangle. The level unit is the schema's.
- **Frequency axis**: linear, or logarithmic from the first to the last point, by the tile's ⋯ menu; a stream scanned by a
  `log_scale` range table starts logarithmic. A peak list (`receiver.peaks`) is drawn as crosses, the final results as
  diamonds in the colour of their trace; the plot's menu adds a peak and tunes the receiver.
- **Waterfall** (`src/WaterfallView.svelte`): one per channel, newest row on top; levels follow the level axis or a
  floor and ceiling, palette and row count in **Display**; the colour bar zooms and moves the scale (a right click lists
  its range entries); a readout names
  channel, frequency, time and level under the cursor.
- <a id="image-views"></a>**Image views**, for a trace stream with a `y_unit`: `s` is a **Spectrogram**, any other unit a
  **Persistence** (the hit bitmap under the traces of the one-dimensional stream), each with a colour scale (Min, Max,
  Auto, palette).

### What each kind of data offers

`lib/data_kind.ts` reads the kind of a stream from the stream, the frame's x unit and the schema's tags. The server's
`measure.methods` names the kinds each measurement takes.

| Kind | Markers | Traces | Other |
| --- | --- | --- | --- |
| spectrum (power against Hz) | every kind, the schema's marker actions | every mode and math | transducers, limit lines, ripple |
| zero span (power against s) | every kind | every mode and math | transducers, limit lines, ripple |
| S-parameters (complex) | every kind but noise | every mode and math | smoothing, delay, time domain, limit format, ripple, de-embedding |
| demodulated IQ | every kind but noise | Clear/write and View | |

## IQ views

A device with an `iq` stream has, beside the spectrum and waterfall of the computed `S.spectrum`, the views of the
capture: I/Q, amplitude (linear or dB), frequency and phase against time (`src/IqTimeView.svelte`), the constellation,
the CCDF beside that of Gaussian noise on a log axis with the levels at 10, 1, 0.1 and 0.01 % (`src/CcdfView.svelte`),
and the demodulated signal and its spectrum. The **IQ views** part of the Traces section sets capture span, filter offset
and bandwidth, demodulation (AM, FM, PM) with post filters and de-emphasis, and the input channel
([measurement](measurement.md#demodulation-of-iq)); an empty box shows what is in force.

### Phase noise view

A spectrum stream offers **Phase noise** (`src/PhaseNoiseView.svelte`): the noise curve of the measurement's result
against the offset from the carrier on a log axis in whole decades, its rows marked. Rows with a limit draw the dashed
limit line, a failing one is marked `FAIL`, and the readout corner says PASS or FAIL. Its level
axis is held like any value axis.
Layout presets do not put it in a tile.

## Layer 2

Layer 2 runs in the server ([measurement](measurement.md), [protocol](protocol.md#layer-2)); the web UI sets it and shows
its results. Settings are held per session and stream (`lib/measure.svelte.ts`) and sent whole with `measure.set`; `sessionStorage` keeps
them per device address for one server run, and a page that opens the device sends them again, without the memories. Only → Center, → Ref level, Signal track and the device's own trace parameters write the device.

- **Traces** (`lib/traces.ts`): one row per line on the plots, with a show switch. Every channel of the stream has one: `S11`, or `Trace 1`
  with the channel's label. It opens to the device's own mode, detector and count where there are any, or else layer 2's
  mode, then math (an operation and a trace or memory), offset and, on S-parameters, smoothing. A channel that is off is a grey row whose switch turns it on.
  - **+ Add trace** adds a derived trace of any channel (an average of the first one until changed; up to 12); only these
    can be deleted.
  - **Store memory** and **Load…** fill the next free of the trace's four memories: a line of the same colour with a dash
    of its own and a row below the trace: name (kept by the page, also the file's), store time, save, show, clear. A
    trace that shows its math hides its memories' lines.
  - **Restart traces** (average and hold); **Normalise** on a device whose generator output is on.
  - **Time domain** (`src/TimeDomainControls.svelte`), on S-parameters: mode, window, start, stop, points, velocity
    factor, fault threshold, gate; typed in metres while the Time domain view shows distance.
- A spectrum computed from IQ has its RBW, window and detector in the Bandwidth section (`src/SpectrumControls.svelte`).
- **Markers**: **+ Add marker** (the server places it on the next free peak), Clear all, peak excursion, → Center and →
  Ref level. One row per marker with kind, frequency, level and, on S-parameters, the S-parameter they are read on, a
  **Δ** button that adds a delta marker to it, and a chevron; it opens to kind, trace or memory, position, channel,
  search base, delta reference, tracking and the peak functions. The schema's marker actions run at the marker.
  - **Signal track** (`lib/track.ts`; a frequency axis with a writable centre): after each sweep the page writes the centre when the active
    marker's signal stands more than 1 % of the span from the middle and 15 dB above the median. It works on one stream at a time, turns
    a marker that searches nothing into a peak marker, and ends with a preset or a refused write.
  - **Display line**: a level drawn across the stream's spectrum and zero span plots; also in the plot's context menu. Held by the page.
- **Measure** and **Standards**: one block for both (`src/Measurement.svelte`), drawn from `measure.methods`: the
  measurements of the data's kind, their fields and the result. The web UI names no measurement.
  - A headline and one row each: name, x, value, limit, margin, PASS/FAIL. A bound reads `≤` or `≥`; a refusal is said
    once, in the headline. The columns are fixed, so a new sweep moves nothing.
  - An empty field shows what the server took, where a row says it. A measurement that asks for averaging turns the
    measured trace from clear/write to average and gives the mode back on leaving, unless it was changed in between.
  - A table field is edited in a dialog (`src/MeasureTableDialog.svelte`): add, duplicate, delete, import and export JSON
    and CSV.
  - Lines, bands and marks on the plot come from the result. A field's role keeps the window and the carrier when another
    measurement is picked.
- Measure also holds **Limit lines** (add, at first ten dB above the trace; import, export, points, format, stop on fail), **Ripple**, **Transducers** and, for a VNA,
  **De-embedding** with port extension. A measurement or noise marker the data no longer answers is dropped.

### Runs over several steps

A stream that can run has a result stream `S.run`; its **Standards** section offers, beside the live methods, **Custom**
and the standards of `run.profiles` (`src/RunControls.svelte`). A standard has a **Version** (newest first) and a **Test**;
its **Steps…** and **Limits…** are read-only with each entry's source, and **Copy to Custom** makes them editable. Then
the profile's inputs, an overall **From** and **To**, **Import** and **Export** of the profile as JSON, **Start**,
**Stop**, **Continue**, **Clear**, and the table of steps and emissions with its CSV export (`src/RunResult.svelte`). The
table dialog shows one column per step or limit; an edge in channel widths has a column of its own, and the plain one is
then the least it may be; a value taken from the channel width or an input reads in words, and what a table does not show
stays in the profile. The pure parts are `lib/run.ts`; what is chosen for the next start, the profile with it, is kept in
`sessionStorage`, the run itself is the server's `run.status`.

- **Step strip** (`src/RunStrip.svelte`), above the views of `S` and `S.run`: a headline (title, step, time left or
  verdict) with **Start**, **Stop** or **Continue**, and one field of equal width per step with its name and state in
  words; the running one has a progress bar. Before a start a click switches a step on or off, afterwards it zooms the
  result to it. The field's menu (right click or the context-menu key): **Zoom**, **Measure again**, **Switch off** for
  the next start. A narrow tile scrolls the fields.
- **Live | Result** in the tile header switches between `S` and `S.run`; a start from the page switches to the result.
- **Result plot**: an ordinary spectrum (markers, zoom, exports, PNG with the run's table) whose frequency axis holds
  every limit and window from the start, logarithmic unless switched, and whose level axis only grows. The limit line,
  the running step's windows tinted, emissions as diamonds, hollow until measured finally, red over the limit. Before a start
  it shows the limits the plan alone gives (absolute, edges and inputs known), grey.
- **Limit lines** are coloured piece by piece by the server's `state`, on every plot and in the PNG: `--limit-pass`,
  `--limit-close`, `--limit-fail`, `--limit-none` (grey: not judged; `limitColor` in `lib/plot.ts`). A failing piece of a
  run or mask is thicker, a limit line marks where the trace fails it; the words PASS and FAIL stay. The rows of phase
  noise say only pass or fail, so its line has no amber.

Keys on a focused plot: arrows move the active marker (Shift: a tenth of the window), up and down to the next peak, `p`
peak, `n` next peak, `c` to centre, Delete removes it.

A right click or the context-menu key on a plot (`lib/menu.ts`) lists what applies under the pointer, in groups; what
has a button in the tile's tool row (Autoscale, export, moves) is not in it.

- On a marker: Marker → center, Marker → reference level; Next peak left and right (this marker moves to that point and
  stays there), Set to peak; Delta marker from this one, Clear delta; Remove.
- Elsewhere: Add marker here, Add peak marker, Delta marker here; Center here, Set start here, Set stop here; Remove all
  markers, Reset zoom (while zoomed). A view without markers or a frequency axis lists what is left.

Menu entries act on the S-parameter or IQ channel of the tile.

## Level view

A `reading` stream offers **Level** (`src/LevelView.svelte`): the value of each channel with a bar on the device's level
axis and the highest value since **Reset max**, a change of the frequency or of the unit; and **Level trend**, the same
values over time in the view below.

## Marker trend

`src/TrendView.svelte` draws what the markers of its stream read over time: the level, the phase of an S-parameter, the
change of the frequency, or the value of the measurement. Under the plot stand the present value, the drift from the first
sample and the spread. A sample is taken from every complete sweep the tile receives, so none while it is out of sight or
its tab is closed; past 8192 every second one is dropped (`lib/trend.ts`), so a run of hours keeps its beginning. The
samples stay with the page until **Restart**. CSV holds all quantities, with the time in UTC. A view that has a table of
its own gives it through `TileTools.csv`.

## VNA views

For streams with complex channels (tag `vna.parameters`): log magnitude, phase (wrapped or unwrapped), group delay,
VSWR, return loss, magnitude and phase, Smith, polar and the time domain. A tile's S-parameter comes first: only views
that fit it are offered (`viewFits`), and a change of view keeps it. The Time domain view turns the transform on
(band-pass) when it is off and has no markers. Smith and polar are canvas charts (Z0 50 Ω) with a readout of Z, |S| ∠ angle or, with the L or C, the series or parallel equivalent (`lumped`, `lib/measure.ts`) under the cursor. A tile of one S-parameter reads
every marker, and its delta, on that S-parameter at the marker's frequency (`markersOnChannel`, `lib/vna.ts`); a tile
of several reads each on its own and names it. Markers read in the tile's format; shown memories and limit lines are drawn where their format matches.

### Calibration

The card shows type and ports of `vna.calibration` (`SOLT 1,2`, `no calibration`, `uncalibrated`), and tiles of
uncalibrated frames carry a chip. The dialog (`src/CalibrationDialog.svelte`) calibrates with a calibration module
(ports, coefficient set, level, temperature override, Detect ports, Start, Abort, Save, Load, Clear) or, where none is
found or by choice, with a manual kit step by step (`src/ManualCalibration.svelte`, sessions kept by the server); **Edit kits…** models the standards
(`src/KitEditor.svelte`).

## Level calibration

A receiver that reads dBFS and tunes its IQ stream (`lib/level.ts`) has in the Amplitude section one line, the unit and
the calibration or why not, and **Calibrate…**; its tiles carry **calibrated** or **dBFS: outside calibration**. While
calibrated, the reference level shows and is written in dBm. The dialog (`src/LevelDialog.svelte`) runs in four steps:
source (an open generator, one set by hand, or a file), connection (drawing, loss, range, the level at the input against
the -20 dBm limit, a check that the tone arrives), progress (K over frequency, time left, the settings to make by hand)
and result. It also lists the stored calibrations: use, rename, delete, export, none.

## Response

A receiver whose center can be set (`hears`, `lib/response.ts`) has a **Response** section that opens
`src/ResponseDialog.svelte`: an open generator is stepped over the frequency or the level (`response.run`). It draws the
level over the frequency or the gain over the level, with the 1 dB compression point marked. **Set as reference** keeps
the run, and later ones are shown against it, interpolated. The run and the reference live in the session, so they outlast
the dialog; CSV exports the points.

## Accessibility

Every control has an accessible name and works from the keyboard: section headers are buttons with `aria-expanded`
described by their summary, the Layout, Settings, Export and ⋯ menus are popovers that Escape closes, the panel divider
moves with the arrows. Text contrast is the AA level in both schemes; a state is never a colour alone.

## Tests

- `lib/measurement.test.ts` and `e2e/measurement_table.ts` (run by `e2e/measurements-*.spec.ts`) hold one row per
  measurement of `measure.methods`; a new one without its row fails them.
- Vitest, `webui/src/lib/*.test.ts`: the pure parts (formats and parsing, layout, sections and summaries, layer 2, VNA
  maths, sessions, protocol, exports). `coverage.test.ts` checks that everything in the golden schemas of `lib/fixtures/`
  has a control or a reason ([conventions](development/conventions.md#the-core-and-the-web-ui)) and that no section is
  made of advanced parameters only.
- Playwright, `webui/e2e/`, one file per area against the sim devices; each file says at its top what it checks.
- `window.__rfb_perf` turns on timing marks that the responsiveness spec reads.
