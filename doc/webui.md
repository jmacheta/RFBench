# Web UI

The web UI is a browser application in `webui/`, served by `rfb serve`. It talks to the server only through
[the protocol](protocol.md) and knows nothing about particular devices: it renders whatever schema a device sends.

## Stack

- Svelte 5 with TypeScript, built by Vite into static files.
- Plots: uPlot (canvas, fast for traces of tens of thousands of points).
- Tests: Vitest for units, Playwright with headless Chromium for end-to-end tests against `rfb serve` and the sim plugin.

## Build

- `webui/package.json` and `webui/package-lock.json` are committed; dependencies are installed with `npm ci`.
- `option(RFBENCH_WEBUI "Build the web UI with Node.js" ON)`; the asan, tsan, coverage and fuzz presets set it `OFF`,
  and then only the placeholder is copied and no `webui` tests are added.
- `webui/CMakeLists.txt`: when `RFBENCH_WEBUI` is on and `find_program(npm)` succeeds and `node --version` is ≥ 22, a custom target `rfbench_webui`
  (part of `ALL`) runs `npm ci` (only when `package-lock.json` is newer than `node_modules/.package-lock.json`) and
  `npm run build` with output in `${CMAKE_BINARY_DIR}/$<CONFIG>/webui`. Without Node it copies `webui/placeholder/index.html`
  there instead (a page saying the UI was built without Node.js) and prints a CMake warning.
- Vitest runs as CTest test `rfbench_webui_unit` (label `webui`). Playwright runs as `rfbench_webui_e2e` (label `webui_e2e`)
  only when `npx playwright --version` succeeds; browsers are installed once by hand with `npx playwright install chromium`.
  CTest passes the path of `rfb` in `RFBENCH_RFB` (`$<TARGET_FILE:rfb>`) and the built web UI directory in
  `RFBENCH_WEBUI_DIR`; Playwright's `webServer`
  starts `$RFBENCH_RFB serve --port 18080 --webui $RFBENCH_WEBUI_DIR`, which loads the sim plugin from `rfb`'s `plugins/`.
  Specs that need a server of their own start it on a fixed port between 18180 and 18980. `RFBENCH_PORT` replaces 18080
  and moves those ports by the same amount, so runs at the same time set it at least 1000 apart; a spec whose port is
  taken fails at once.

## Screens

- The page has no title bar and no header controls: the colour scheme switch (auto, light, dark) sits in the General
  card of the device rail (Workspace below). Auto follows the system's `prefers-color-scheme` and is the default;
  a choice the user made is kept in `localStorage`.
  The `?scheme=` URL parameter overrides the choice for one page load and is not stored.
- **Devices**: the result of discovery and the open devices; open and close a device (a slow open shows the note of
  `device.opening`); shows who controls each as "this window" or "another client", never a client id.
  - The error of a refused open or close stays until the next open or close. A device discovery finds twice (same label
    and serial, over the network and over USB) says so on both rows.
  - Each discovery round also reads `devices.list`, so what other clients open or control shows.
  - Discovery runs on its own while this screen is shown and stops when it is left: one `devices.discover` at a time, the
    next one `discover_interval_ms` (2 s, `webui/src/lib/discovery.ts`) after the previous one ended. The measured time of
    one `devices.discover` on the bench (2026-12-11, `rfb devices --log-level debug`, one plugin per run and every plugin
    in one run): sim 1 ms, tinySA 2 ms (its sysfs scan), FSH 80 ms at a configured address (`*IDN?` over the LAN),
    soapy 21 ms (SoapySDR enumerates its drivers), and 80 ms with all of them in one run — the round waits for the
    slowest driver under the server's shared 5 s deadline. The interval is 25 times the slowest driver, so a page never
    asks for a discovery the server is still answering.
  - The discovered and the open devices come in the server's order, sorted by plugin name, then label, then address
    (doc/protocol.md); the page never reorders them; discovered rows are keyed by address, open rows by session id.
  - A Recordings table lists the server's IQ recordings (`recordings.list`, read as often as discovery runs): name,
    device, date, centre, sample rate, length, size and gaps. Open opens it as a device, Data and Meta download its two
    files, Delete asks with `window.confirm` first. A recording being written has Open and Delete disabled, one with
    unreadable metadata shows why. The table of discovered devices leaves the recordings (`file:` addresses) out.
  - An Address field opens a device discovery does not list (`device.open` with the typed address).
  - A device the server closed is named with the reason, here and on its "not open" tiles.
  - A small line under the heading shows the time of the last finished discovery, a "Discovering…" mark while one runs
    and the interval ("every 2 s"); there is no Discover button.
  - Every row names its device by the display name (`label` plus the last six characters of the
    `serial`, `R&S FSH20 · 55/030`; a label that holds the whole serial stands alone); the address stands under it as a
    detail. The headings "Open devices" and "Recordings" name their tables, whose captions are read by assistive
    technology only. An open device row has a Close button that
    sends `device.close`; its answer and the `device.closed` event both take the row out of the list.
- **Device**: the workspace: the tile grid fills the page and the device rail (the device panel) stands hidden beside
  it — one ☰ at the top left brings it, over the plots or pinned beside them (Workspace below); the tiles are views only and
  carry no device chrome.
  - The card of a device, from top to bottom: a button that folds the card to its header, its display name — the `label` and short `serial` of its `devices.list`
    entry, the schema's `device_label` until that entry arrives, the session id as a tooltip — under its colour dot
    and colour edge, "Refresh" and its control button ("Take control", or an "In control" mark and "Release control");
    the state chips — the correction or calibration state (`vna.calibration`, for a VNA the key of the calibration
    dialog below, or the transducer states), the run
    state (continuous or armed, streaming for a device with only iq streams) and the position chip when the schema
    carries a parameter tagged `device.position` (the label of the `position.fix` value with the satellite count —
    `Low · 8`; no chip while no fix is valid), a `not responding` chip while the server reports `device.unresponsive` — and Run/Stop and Single; then the chips (for a VNA a **Calibration**
    key first, which opens the calibration dialog) — the schema's chips as keys that open
    their fields inside the card, any number of chips open at once, each under its chip's name when more than one is, the
    rail scrolling when the cards need more room than it has. A long name wraps in the header.
    There is no Details key and no values list: every parameter of the schema sits in a chip;
  - Run/Stop writes the parameter tagged `spectrum.continuous` (the button reads Stop while it is true, Run while it is
    false) and Single runs the action tagged `spectrum.single_sweep`; each exists only for a schema that has the
    parameter (writable boolean) or the action, and is disabled without control, its tooltip saying to take control. That
    action has no second key in the Sweep chip.
    Alt+R toggles Run/Stop and Alt+S starts a single sweep for the focused tile's device when this client controls it.
    While the write is under way (it can wait for the sweep to end) the button reads Stopping… or Starting….
    A stopped device sends no frames, so every tile of it — trace and waterfall — keeps the last frame, not greyed;
  - an IQ recording row (Record with its limit, or the progress and Stop) for a schema with an `iq` stream, except where
    both `iq.center` and `iq.sample_rate` are read-only: that stream is a playback, and recording it would copy the file;
  - the status strip of the card: the busy countdown, the fields whose write has waited 300 ms ("Sample rate pending",
    whether or not their chip is open), every running operation with its progress and, when it is
    cancellable, its Cancel button, and the outcome of the last one; it stays visible whichever group is open or
    closed; the provenance of the shown frame stands under every plot. An operation's result reads as the action's
    result labels and units (`Frequency: 100 MHz`); a `bytes` result is downloaded as a file named by its id (the
    tinySA's `screen.png`) and reads `saved as <id>`;
  - a collapsed "Device log" at the foot of the card holds the last 20 `device.log` lines, once there is one;
  - the card is built from the schema (`lib/groups.ts`): the keys are the common chips —
    Frequency, Input, Bandwidth, Amplitude, Sweep, Trigger, Position, Setup, Traces, Markers, Measure, Generator — in that
    order, and a chip appears only for a schema that fills it. A parameter's place is decided by its schema group when
    the group's id names a chip (the plugin declares the groups; the FSH's `frequency`, `amplitude`, `setup`, `position`
    and `markers`, the tinySA's `sweep`, `amplitude` and `setup` and the SDR's `input` — the receiver and its antenna —
    among them), else by its tag (`spectrum.center` and friends in Frequency,
    `spectrum.rbw`/`vbw`/`vna.if_bandwidth` in Bandwidth, `spectrum.ref_level`/`attenuation`/`preamp`/
    `level_unit`/`display_range` and `correction.transducer` in Amplitude, `spectrum.sweep_time`/`continuous`/
    `single_sweep` in Sweep, `spectrum.trigger` in Trigger, `device.position` in Position, `device.mode` in Setup,
    `spectrum.detector`/`trace_mode`/`average_count`/`trace_enabled` in Traces, `generator.*` in
    Generator); an `auto_of` switch belongs to its target's chip, and everything a tag and a group do not name goes
    into Setup — the More group is dissolved. Inside a chip the parameters of another schema group than the chip's
    stand under that group's label, and a group of more than two read-only tables is one table with a selector. A parameter that is not in force (`applies_when`, doc/device_model.md#3-schema:
    AM depth with a CW waveform) is hidden. A chip toggles its fields inside the card and leaves the others
    as they are; Escape closes the chip opened last and, with none open, hides an unpinned rail. For a schema with a trace stream the card adds the
    layer-2 Traces, Markers and Measure chips of Layer 2 below into that order. The three chips render their own controls (`TracesControls`, `MarkersControls`, `MeasureControls`); a plugin's
    `markers` group — the FSH's marker actions today — shows its actions in the Markers chip.
    The Transducers parameters (`correction.transducer`) sit in the Amplitude chip under their own sub-heading, so an
    SDR — which carries no `correction.transducer` — shows no sub-heading.
  - Every field sits in the chip grid `label | value box | unit column` (`src/Parameter.svelte`): the boxes of one chip
    share one left edge and width, the unit column has a fixed width, so a `%`, a `dBm` or a changed SI unit never
    shifts a box; a choice box spans the box and the unit columns and sizes to its longest label, never truncated.
    Control per parameter type: `boolean` switch; `integer`/`real` number field with unit and, when `ranges` has one entry, a slider
    (logarithmic when `log_scale`; a continuous `log_scale` range steps through 1-3-10 with its ends, as an
    analyzer's knob does); two or more `allowed` values are the slider's only positions, a single one a select; an
    `integer` slider sends whole numbers; the field still takes any value, which the device may coerce — and a value
    entered into an `allowed` list snaps to its nearest entry first (a tie to the smaller one), the device's own rule
    staying; `choice` select; `text` field; `table` a table of its
    columns, its cells editable when the parameter is writable (a write sends the whole table), with a **Read** button
    while it has no value; arrays and bytes read-only views. An SI field — a `Hz` or `s` parameter — is a plain text box: no slider,
    no allowed-list select, SI-prefixed text only. A parameter with `auto_of` draws its label on its own line with an
    indented "auto" caption above the switch, and its value box on the switch's line; the box is read-only — focusable
    and copyable, not disabled — while auto is on and then shows the device's value. `read` access: read-only display.
  - Number fields take an SI prefix, a decimal comma or point, and an optional unit equal to the parameter's unit,
    case-insensitive. A bare number is in the unit the field shows (`110` in a box reading `98` `MHz` is 110 MHz);
    a typed prefix or unit wins: `100M`, `450MHz`, `450 M`, `100 MHz`, `100mhz`, `2.4G`, `1,1g`, `868,5M`, `1.5k`, `433.92 M`,
    `1e6` and `-30` all parse. The prefixes are
    case-insensitive where that is unambiguous: `k`/`K` kilo, `g`/`G` giga, `t`/`T` tera; `M` is mega, and `m` is mega in
    a field whose unit is `Hz` but milli in any other unit; `u`/`µ` micro, `n`, `p`. So `1g`, `1G`, `1 GHz` and `1ghz`
    all give 1e9 in a `Hz` field. A unit with `dB` in it (`dB`, `dBm`) takes no prefix. Text that is no quantity of the
    field shows a message beside it — `not a number` or `unknown unit `x`` — keeps the typed text and sends nothing,
    so the field keeps the value it had.
    An `Hz` or `s` field shows its value in the unit with the shortest exact representation — a mantissa of at least 1
    and below 10 000 preferred (`502,326` MHz, not `502326` kHz), the larger unit on a tie, the mantissa at the field's 6 significant digits — with the decimal comma and
    the readouts' minus sign (U+2212): `868` Hz,
    `8,68` kHz, `450` MHz, `1101` MHz, `1,1` GHz, `868,5` MHz, `120` ms.
    Every other numeric field keeps the prefix rule — the prefix that holds the mantissa in 1..999, at most 6
    significant digits and trailing zeros dropped — and shows the same split: the mantissa in the box, the scaled unit
    in the unit column (`300` mV, `2,4` GHz). A value of an empty unit stays plain when it is an integer (`450`);
    a non-integer of an empty unit takes the prefix rule with no unit appended; 0 shows plain whatever the unit.
    Integer parameters still reject fractions after the prefix is applied. A read-only display — the read-only value
    fields — shows at most 4 significant digits (`9,863` kHz, `100` MHz, `2.5` MS/s).
  - The fields of the Traces, Markers and Measure keys parse text the same way and apply on Enter or on leaving the
    field. A setting the server refuses goes back to the last accepted one, its reason shown.
  - A field's tooltip holds its description and the permitted range or values. A value the device cannot tell is an
    empty box with `—`, without a slider; a read-only boolean reads yes or no. While a write is under way the box shows
    the sent value, marked pending.
  - A value is sent on Enter or when the control loses focus; the control shows the read-back value — the `device.values`
    event that precedes the response (doc/protocol.md) — and beside it the outcome of the write: a `coerced` outcome
    shows the value the device applied (`coerced to 12.35 kHz`, the read-only form), a `rejected` outcome
    shows the plugin's message. A value coerced by so little that the box shows what was asked for gets no notice.
  - Actions are buttons inside their chip; `prompt` is shown in a confirmation dialog first; a long action shows its
    progress and a Cancel button in the status strip when `cancellable`.
  - A busy device shows "busy until hh:mm:ss" and a countdown in the status strip; while it waits for an external event
    (`device.busy` with `until` null, the device model §4.5 trigger wait) it shows the event's note — `waiting for
    trigger`; writes made meanwhile are shown as pending beside their field.
  - A write refused after its field has gone (the chip was closed) is told in the status strip as an operation's error.
  - Without the control token the panel is read-only and offers "Take control".
  - "Refresh" reads all values (`device.read` with empty `ids` and `refresh: true`) and shows them.
- **Plots**: one trace tile per `trace` stream, one line per channel (S-parameter streams have the views of
  [VNA views](#vna-views), other complex channels show as magnitude in dB; `iq` streams are not plotted themselves but through what the server computes from them ([IQ views](#iq-views)), and a stream
  of two-dimensional frames has the [image views](#image-views) instead): x axis with its unit (Hz scaled to kHz/MHz/GHz, a time in s, ms, µs or ns by its span), y axis with the channel unit, the readout corner of
  Layer 2 in the plot's top-right corner, the provenance line of Layer 2 under the plot and — when the plot's
  "Provenance" toggle is pressed — the full provenance of the shown frame (RBW, detector, trace mode, …). Frames whose settings sequence is older than
  the last write are drawn greyed until a valid one arrives. A plot redraws at most once per animation frame with the newest
  frame only: frames that arrive between two redraws are dropped, so a stream faster than the display costs the main thread
  no more than the display's rate.
- **Overload and input badges** (`src/PlotBadges.svelte`, `lib/badges.ts`): every plot that shows device frames — the
  trace view (a zero span included), the VNA views and the waterfall — shows a red `OVLD` badge in the plot's top-left
  corner while the newest frame of its stream carries `overload` and for 1 s after, so a flickering flag is still seen;
  its tooltip names the device. A frame's `input_warning` (doc/protocol.md#binary-frames,
  [measurement](measurement.md#input-warning)) shows an amber `INPUT` badge (`near`) or a red `INPUT MAX` badge (`over`)
  beside `OVLD` with the same 1 s hold, its tooltip carrying the level and the maximum. Beside them a `PASS` (green) or
  `FAIL` (red) badge while the newest frame's `measure` header carries `limits` (doc/protocol.md#layer-2), a grey
  `NOT EVALUATED` one when a line was skipped and none failed, its tooltip
  naming the failing lines and their worst margins, or why a line was skipped (also shown under the line in the Measure
  key), and a second one for `ripple` naming the failing bands and their
  measured ripple (doc/measurement.md#ripple-limits); the badges show the newest frame's verdicts, without a hold, and
  each is hidden while the stream holds no limit line or no ripple table. A third one, amber `GATED`, shows while the
  newest frame's `measure` header carries `time_gate` (doc/protocol.md#layer-2), its tooltip naming the gate's two edges
  in their SI seconds, and clears with the frame that carries none — the server writes `time_gate` only for a gate that
  validated and was applied, so a refused gate shows no badge, and the gate is a setting the server reports per frame,
  not a verdict. Amber `PARTIAL` (a sweep still arriving, `complete` false) and `GAP` (samples or sweeps were lost)
  follow the frame's flags with the 1 s hold. The
  badges belong to the plot's
  own device's frames: a tile of another device shows none, and the split layout shows them on every plot of the tile.
- **Waterfall**: a view (below) that draws a spectrogram of a trace stream from the frames of its own subscription
  (`webui/src/WaterfallView.svelte`, `lib/waterfall.ts`). It draws one waterfall per channel of the stream, stacked
  vertically in the tile at equal heights, each labelled with the channel's name as the trace legend names it; a
  single-channel stream shows no label strip. A tile too short for all of them keeps a minimum height of 120 px per
  waterfall and the stack scrolls. Every canvas has one canvas pixel per device pixel across and as many rows as the
  tile's `rows` setting; the newest frame is the top row and the history moves down by copying the canvas onto itself.
  A row is that channel resampled to the width (the maximum of the bins in a pixel), coloured by the palette between two
  levels; every channel of the tile draws with one shared level scale and palette, with the colour bar and the x window's
  two ends under the stack. A change of the x window (unit, first or last value, point count) or of the canvas size
  clears it. It greys while the shown frame is stale. The canvases keep the trace view's left margin and right margin
  (50 + 30 px axis and label, 12 px), so a waterfall tile above or below a trace tile of equal width lines up with its
  plot area. The Display button of the tile opens a popup with the tile's settings, which every channel draws with:
  follow the level axis (default) or a floor and ceiling in the stream's unit, the palette (turbo, gray, heat) and the
  row count (20 to 2000, default 300). Following takes the device's level axis, or, when the device has no level tags, the held
  default of the Value axes item below. The colour bar under the stack is the scale's handle: a click opens the settings,
  the wheel zooms the scale and a drag moves it (either switches following off); the popup and the context menu also have
  **Fit once** (floor and ceiling of the sweep on screen, in whole 10 dB steps). ◂ and ▸ beside the bar say that the newest
  row has data below or above the scale. Under the cursor a readout names the channel, the frequency of the
  bin the column's maximum came from, the time of the row's frame and the row's own level — the resampled value its
  pixels were coloured from, so a level outside the scale reads back its true one; it follows the rows that scroll under
  the pointer and shows only where a drawn row is.
- <a id="image-views"></a>**Image views** (`lib/spectral2d.ts`, `src/PersistenceView.svelte`,
  `src/SpectrogramView.svelte`, `src/ColorScale.svelte`): a trace stream whose schema entry states a `y_unit` delivers
  two-dimensional frames, and the trace, waterfall and Traces/Markers/Measure lists leave it out. The `y_unit` picks the
  view: `s` is a **Spectrogram**, any other unit a **Persistence**. A device with such a stream starts with its own
  layout: one tile, or two stacked when there is a spectrogram (persistence on top).
  - **Persistence** is the trace view of the device's one-dimensional spectrum stream (the one of the same group, else the
    first) with the hit bitmap painted under the traces; the traces, markers, axis controls and context menu are those of
    a trace tile. The level axis starts as the bitmap's own (a manual range or Autoscale goes before it), and a legend
    names each trace with its `trace[n].mode`. A cell without a hit is transparent; the colour is logarithmic in the hit
    count. The colour scale runs from 0 to the next 1-2-5 step above the most hit cell seen since the window changed, so
    it grows and does not shrink.
  - **Spectrogram** draws the frame's rows as they come, the newest on top, frequency across with the trace plot's side
    margins, the age of the first, middle and last row beside it and a readout under the cursor. Its colour scale is the
    device's level axis, else the first complete sweep's lowest to highest level in whole 10 dB steps, held.
  - Both have the colour scale as a row under the plot: a legend, typed Min and Max (the user's range, kept in the tile
    settings `ranges.colour` with its unit), **Auto** to drop it, and the palette (`palette`).
- **Value axes** (`lib/axis.ts`, `src/AxisControl.svelte`): no value axis moves from sweep to sweep. A device that
  carries the tags `spectrum.ref_level` and `spectrum.display_range` gives a spectrum's level axis
  `ref_level − display_range … ref_level`, and it moves with those values. Every other axis is fitted to the first
  complete sweep of what it shows and then held, also over a maximized tile and another tab; it is fitted anew when the
  thing shown changes: the view or format, the channels, the x window, the unit, an applied memory math or the
  transducers. While only partial sweeps (`complete` false) have arrived, the fit of the first one stands in, so the axis
  settles once. The fits:
  - a level in dBm, dBµV, dBFS, …: whole 10 dB steps, at least 5 dB above the highest value and at least 100 dB high, counted up from the noise; a
    ratio in dB (memory math) at least 40 dB; any other unit of a spectrum its values in 1-2-5 steps;
  - log magnitude and return loss: as above, at least 40 dB high;
  - wrapped phase ±180°; unwrapped phase the points within 30 dB of the channel's peak in 90° steps, at least 180°;
  - group delay: the points within 30 dB of the peak without the outermost 2 % on each side, in 1-2-5 steps, at least
    10 ns;
  - VSWR from 1 to the highest value, between 2 and 10;
  - time domain: the response with 10 % above it, at least 0.1 (linear) or 40 dB;
  - the polar chart's radius is 1; the Smith chart's plane is fixed.

  Data outside an axis is clipped, and a small triangle at the top or bottom of the plot area (right side for a second
  y axis, a line of text on the polar chart) says so.

  Each y axis (and the polar radius) has the user's own range on top: a click on the axis opens Min and Max with the
  unit, **Set**, **Fit once** (the fit of the sweep on screen, kept), **Auto** (fit every sweep) and **Reset** (back to
  the held or device axis); the wheel over the axis zooms about the pointer, a drag moves it, and from the keyboard
  Enter opens the fields, the arrows move and `+`/`−` zoom. The same actions are in the plot's context menu. A range is
  kept in the tile's settings with its unit — it survives a reload and goes into the layout export — and does not apply
  in another unit. A trace plot's "Autoscale" checkbox (off by default) is its Auto and drops the manual ranges. The x
  axes keep their drag zoom.

  The level unit is the schema's: the reference-level field shows the `unit` of the `spectrum.ref_level`
  parameter, the y axis label the frame's channel unit, and the `unit.power` choice (tag `spectrum.level_unit`) sits in the
  Amplitude group; a unit write is a schema change, and the `device.schema` event re-renders all of it (device model §5 Units).
- **Transducers**: the parameters tagged `correction.transducer` (device model §5) sit in the Amplitude chip under
  their own "Transducers" sub-heading — the
  factor selection as a select of the device's factor names, the state as a switch, the unit as read-only text. Nothing
  is device-specific: the sub-heading appears for a device whose schema carries the tag, and a device without it (the
  SDRs) shows none; the factor list arrives as the choices of `.select` with the schema. A choice value outside its choices — a
  factor label the device reports but its catalog does not name (fsh.md §3) — shows as an extra option carrying the raw
  value, for the select would otherwise render blank.

- **Lost connection**: when the connection ends under a page, on either screen, a banner (`role="alert"`) says
  "Connection to the server lost. The screen shows the last received data." with a **Reconnect** button that reloads
  the page; there is no automatic reconnect. The screen keeps the last data, greyed and `inert`: no control, chip,
  tab or plot takes input, no window holds control, nothing shows as busy or running, open dialogs close and the
  discovery stops. The tiles' CSV, Touchstone and PNG exports keep working. A network that goes silent (a pulled
  cable) closes nothing: after 5 s without a message the page asks `devices.list`, and 15 s without any message later
  the connection counts as lost.

## What each kind of data offers

`lib/data_kind.ts` reads the kind of a stream's data from the stream, the newest frame's x unit and the schema's tags,
never from a device name, and every chip offers only what that kind can answer:

| Kind | Measurements | Markers | Traces | Other |
| --- | --- | --- | --- | --- |
| spectrum (power against Hz) | channel power, ACLR, OBW, CNR, harmonics, TOI, peak table | every kind, noise included, and the schema's marker actions | every mode and math | transducers, limit lines, ripple |
| zero span (power against s) | burst, gate, AM depth | every kind, noise included | every mode and math | transducers, limit lines, ripple |
| S-parameters (complex) | cable loss (against Hz only) | every kind but noise | Clear/write and View, no math | data math, smoothing, delay, time domain, limit format, ripple, de-embedding (against Hz) |
| demodulated IQ (`S.demod`, `S.audio`) | none | every kind but noise | Clear/write and View, no math | |
| IQ (the `iq` stream itself) | none | none | none | nothing is plotted |

A measurement or a noise marker the data no longer answers (a change to a zero span) is dropped from the settings sent
to the server: the measurement is cleared and the noise marker becomes a fixed one.

A device with nothing to plot (a calibration module, a device in a generator mode) gets no view: its tile shows the
device card with every group open, without the view select, the exports and the split buttons, the layout presets are
disabled, the rail card shows no chips, and the tile device lists leave the device out.

When the views a device offers change (a mode switch), its tiles in the tab become those of the new mode: the ones
arranged there the last time, else the start layout of the new kind (one plot for a spectrum, four for S-parameters).
They take the place of the device's first tile, and the tiles of other devices stay as they are; with the same other
devices as before, the whole arrangement of the mode comes back.

A plot without a sweep of the current settings says why after a second: `Sweeping… n %` with the progress bar of
`device.progress`, what the device waits for, `Stopped`, or `Waiting`.

## IQ views

A device with an `iq` stream has, beside the spectrum and waterfall of `S.spectrum`, seven views of the capture the server
computes (`lib/views.ts`, `lib/iq.ts`); no other device offers them.

- **I/Q**, **Amplitude**, **Frequency**, **Phase vs time** (`src/IqTimeView.svelte`, stream `S.time`): one quantity
  against the capture's time in the plot of the trace view. Amplitude has a **Scale** switch, linear or dB. The y axis
  starts at ±180° for the phase and ± half the filter's bandwidth for the frequency, so noise never sets it; I/Q and
  amplitude hold the range of the first capture until the capture's settings change. The manual range, Autoscale and the
  menu work as in the trace view. A click places a marker on the view's first channel; a marker shows in the view that
  draws its channel.
- **Constellation** (`src/ConstellationView.svelte`, stream `S.constellation`): the capture's points on a square with the
  same scale on I and Q, held like the amplitude; the radius handle sets it by hand. Points outside are counted above
  the chart.
- **Demodulated** and **Audio spectrum** (`src/IqTimeView.svelte`, streams `S.demod` and `S.audio`): the AM, FM or PM
  signal against time and its spectrum against frequency, the demodulation's numbers and warnings in the plot's corner
  ([measurement](measurement.md#demodulation-of-iq)). The signal's y axis is symmetric around 0 and held like I and Q;
  the spectrum's spans 100 dB and is held. With the demodulation off the view says so. Markers work as in the other
  views; no measurement of a level applies to them.

The **IQ views** section of the Traces chip (`src/IqControls.svelte`) holds **Capture span**, **Filter offset** and
**Filter bandwidth**, and **Demodulation** (Off, AM, FM, PM) with, while it is on, **Post low-pass** and **Post
high-pass**, and for FM **De-emphasis**, and, for an IQ stream of several channels, **Input**, the channel the views are taken from, sent as `measure.set`
`iq_view` to all computed view streams of the IQ; empty boxes show what is in force, their tooltips
what the sample rate allows. CSV exports the drawn channels (the constellation's points as I and Q), PNG the plot.

## Layer 2

Layer 2 runs in the server (doc/measurement.md, doc/protocol.md#layer-2); the web UI sets it and shows its results.
Nothing is device-specific: it works on every trace stream.

- **Settings** (`lib/measure.svelte.ts`): per device session and trace stream, the server's traces (number, source,
  mode, average count, math — `traces`), the markers (each with its trace, `enabled` and `reference`) and the
  measurement, held in the browser and sent whole with `measure.set` on every change. The device's own traces
  are not stored: they are derived from the schema (`lib/measure.ts`, `devTraces`) and merged into every send at their
  channel numbers as clear/write traces: every `trace[n]` channel of the stream is one, so every trace the device draws
  has a section.
  The `measure.set` answer carries the server's effective marker list after the peak chain (doc/protocol.md#layer-2),
  which replaces the stored markers. Which traces and which memory slots are drawn is browser-side per session (the
  Traces chip's Show switches); the slots' files arrive with the answer of their store or load. A new session (the
  device watched again) starts with none.
- **Traces chip** of the card (`src/TracesControls.svelte`), for a schema with a trace stream: the same stream select —
  shared per session — then a **Reset** button (`measure.reset`: restarts the average and the hold of every trace), then
  one collapsible section per trace, the device's own first and the server's after, in trace
  order. For a spectrum computed from IQ (`S.spectrum`) a section **Spectrum from IQ** above the traces holds
  **RBW** (empty: automatic), **Window** and **FFT detector**, sent as `measure.set` `spectrum`; the tile's provenance
  line names the RBW. The session asks the server for such a stream only while a tile shows it (`device.watch` `latest`),
  so a device with its own trace stream shows that by default. A section's header shows the trace's colour dot, its number (`T1`), a badge `dev` or `srv` and a summary of
  readable labels — `T1 · Clear/write · Auto peak`, never a raw id — with a master switch (which traces the tile draws,
  browser-side per session; every non-blank trace is shown by default) and, on a server trace only, a trash that removes
  it. The device's sections carry the device's TRACE menu parameters as device controls (writes, needing control): its
  trace mode (`trace[n].mode`), detector (`spectrum.detector` per channel — the stream's `detector` for `trace[1]`),
  sweep count (`trace[n].average_count`) and enable switch (`spectrum.trace_enabled`, the channels but `trace[1]`,
  which is always delivered); a read-only one — a setting shared with another trace — is shown disabled. Where the
  schema names the channels (`channel_labels`), the section's summary, the Source selects of the sections, the markers
  and the limit lines and the waterfall's captions use the names. A device trace that is off delivers no channel and has no section; its enable switch
  stands above **+ Add trace**. The device's trace parameters of a stream without trace channels (a VNA's sweep average
  count) are in the Sweep chip. A server section carries the layer-2 settings: the mode (Clear/write, Average + count,
  Max hold, Min hold, View), the source (the stream's channels; the stream's first channel while the setting names none) and the math — None, `Ta − Tb`, `Ta + Tb` (power) or
  `Ta − MEMn` with its slot — and a **→ MEM** button that stores the trace into the first memory slot that holds none.
  **+ Add trace** adds a server trace at the lowest free number, up to T6 in total; with none added the chip shows the
  device's sections and the button only. Beside it, **Normalise** shows on a real stream of a device with a generator
  output (the tag `generator.output`) while the output is on and its tracking mode (`generator.tracking`, where the device
  has one) is not off: it stores trace 1 into MEM1 and sets the stream's `memory_math` to MEM1, so with a through connected
  the plot then shows the gain against it in dB around 0 dB (doc/measurement.md#trace-math). While a memory math is set
  the button reads **End normalising** and takes it away, and the reason why the math does not apply stands below. The chip applies to every trace stream, S-parameter streams included (which offer Clear/write and View only): their
  channels pass through trace processing unchanged (doc/measurement.md#trace-processing) and a server trace sources them
  like any channel. A stream of complex channels (the VNA's) also gets a **Data** section above the traces: a **Math**
  select — None or `Data / MEMn`, the stream's `memory_math` — with the reason under it when the math did not apply,
  **Smoothing** (the moving average's width in % of the span, `smoothing`, 0 switching it off) and **Delay** (the group
  delay aperture's value with a `pts`/`Hz` unit select, `delay_aperture` and `delay_aperture_unit`; an Hz text takes an
  SI prefix), then a **Time domain** group in the same chip grid (doc/measurement.md#time-domain): **Mode** (Off,
  Low-pass impulse, Low-pass step, Band-pass), **Window** (Rect, Hamming, Hann, Kaiser) with **Kaiser β** when the
  window is Kaiser, **Time start** and **Time stop** as SI text inputs — the box shows the SI mantissa, the unit column
  the prefix, and the transform's effective range as the placeholder — **Points**, **Velocity factor** and **DTF
  threshold** (dB), and **Gate** with its **Gate start**, **Gate stop**, **Gate shape** (Rect, Normal, Wide) and **Gate
  type** (Band-pass, Notch) once it is checked. The unit the group's time boxes are typed in follows the device's first
  Time domain view tile: metres when that view's **Distance** switch is on, seconds otherwise — a metre text converts
  with the velocity factor by the reflection's round-trip rule on an S11/S22 tile and the one-way rule on an S21/S12
  tile, and the server always gets seconds; an empty box leaves the field unset. A tick on the Gate box seeds a valid
  interval around the transform's highest peak, or — before a frame has carried a transform — 0…1/(10Δf) from the
  stream's frequency step, so the first tick sends a gate the server accepts while the device runs; a tick on an
  interval already above its start keeps it. Every field of the group is sent as the stream's `time_domain`, so the
  chip's values and the server's defaults agree. All in the chip grid, and a **→ MEM** button that stores the stream's data into the first free slot. Under the traces, one section per memory slot MEM1–MEM4 — the slot, the stored time and the trace
  it came from (`MEM1 · 12:07:10 · from T1`), or `empty` — with a show switch (drawn beside the live trace), a trash
  that clears it (`measure.clear`), and Save (downloads the slot's file, `measure.save`) and Load (uploads a file,
  `measure.load`) inside. A refusal (a store with no frame yet or from a blank trace, a load whose file does not fit
  the stream) shows as the chip's error; a math that did not apply to the shown frame shows its reason under the Math
  select. The slot's file arrives with the answer of its store or load and is kept per session and stream — a page
  reload keeps no files, the user loads them again. The chip carries no trigger control: the trigger is per acquisition,
  not per trace (device model §5 Trigger). The `spectrum.trace_enabled` tag maps to the Traces chip, so its parameters
  stay device controls of that chip.
- **Markers chip** of the card (`src/MarkersControls.svelte`): the same stream select, then **+ Add marker**, **Clear
  all**, the **Excursion** field (dB, default 6: the peak excursion of the server's peak searches, `excursion` of
  `measure.set`), and — when the schema carries a writable `spectrum.center` and the shown frame's x axis is in Hz — **→
  Center**, and **→ Ref level** for a marker on a real channel; the two writes act on the active marker (ordinary
  parameter writes of the parameters tagged `spectrum.center` and `spectrum.ref_level`, needing control) and are
  disabled without it. Center writes the marker's x, so it shows only when the x axis is in Hz: in a zero span the x is
  seconds and the centre a frequency, not the marker's x. Reference level writes the marker's level, so it shows only
  for a marker on a real channel (a complex channel's `y` is re/im, not a level). Each marker is a collapsible section —
  its name (`M2`), a summary of readable labels (`Next peak · T1 · Δ M1`, with `off` when switched off), an on/off
  switch and a trash — and inside: the kind (peak, min, next peak, peak left, peak right, fixed, noise, N dB down — a
  relative kind set on a marker that carries no `of` takes the marker before it as its search base), the trace
  (`T1`–`T6` or a memory slot MEM1–MEM4: `trace_no` or `trace` of doc/protocol.md#layer-2), the delta reference (an
  earlier marker or none), the track switch for the searching kinds, the distance of an N dB down marker, and the peak
  functions **Set to peak**, **Set to next peak** (of the marker before it) and **Set to minimum**. The schema's
  `markers` group actions — the FSH's frequency counter, noise marker and N dB down — sit in the chip as buttons, run
  with the marker's position. A fixed or noise marker has a **Position** field. With more than one channel a marker names its channel, and a next-peak, side-peak or
  N dB down marker the marker it searches from. **+ Add marker** adds a tracking peak on the active marker's trace and leaves the
  placement to the server's peak chain (doc/measurement.md#markers): the first marker on a trace stays a peak, each
  further one becomes the next peak below it, so two tracking peak markers never sit on the same peak. The active marker
  is the one whose section was opened, or the newest one. Markers are named `M1`, `M2`, … in the order they were added;
  a delete keeps the others' names, drops the markers placed relative to it and clears the deltas to it. Layer 2 needs
  no control: a watcher sets its own, except the → Center and → Ref level writes, which need it.
- **Measure chip** of the card (`src/MeasureControls.svelte`): only the measurements layer 2 computes — a select of
  them (`lib/measure.ts`, `measurements`), listing those of the stream's data kind: the spectrum measurements (channel power, ACLR, OBW, CNR, harmonics,
  TOI and the peak table), the zero-span measurements (burst, gate and AM depth) or, for S-parameters, the cable loss
  (doc/measurement.md#measurements)
  — the chosen one's settings in the chip grid (label | box | unit; SI text fields for
  the Hz and s fields, no overflowing box at 1366×768; the OBW adds a **Mode** select of x % power and x dB down, the ACLR
  one offset | width row per adjacent channel with its ✕ button and **+ Add adjacent channel** up to four pairs)
  and the newest frame's result of the chosen one below them as a
  compact table (`lib/measure.ts`, `measurementRows`: one `label | value` row per result field of the kind, the value
  carrying its unit; dB values with 2 decimals, `%` with 3 significant digits, neither with an SI prefix; a value
  with a level, as of a harmonic or a peak, takes a second row), the optional Hz and s fields showing the placeholder `auto`,
  its headline value also in the readout corner. A measurement the server does not compute is
  not listed; nothing is mock. Below it the **Limit lines** section (doc/measurement.md#limit-lines): **+ Add line**,
  an **Import** button (a JSON or CSV file, `measure.limit.import`), and one collapsible section per line — its name,
  a summary of readable labels (`Upper · T1 · dBm · 2 points`), a show switch (which lines the plots draw, browser-side
  per session, like the traces' Show switches) and a trash — and inside: the kind (Upper, Lower), the trace
  (`T1`–`T6`), the interpolation (Linear, Log), the **format** (Log mag, Phase, Unwrapped phase, Group delay, SWR,
  Linear mag, Real, Imaginary — the format an absolute line on a complex channel compares in, doc/measurement.md#limit-lines; the unit
  field follows the format's unit, and a relative line stays in dB), the unit, the reference (None, Reference level, or
  a marker of the stream — relative lines, `dB` offsets), a point table (one row per point: the x in an SI text field of
  the frame's x unit, the y, and a remove button; **+ Add point** adds a point a tenth of the window further, or, on a line that reaches the window's end, in
  the middle of its last segment), **Export JSON** and **Export CSV** buttons
  (`measure.limit.export`, the file downloads), and the section's **Stop on fail** switch (`stop_on_fail` of
  `measure.set`: a failing frame stops the device's run; the verdicts live on the plot's badge and the readout
  corner). Below it, on S-parameter streams, the **De-embedding** section
  (doc/measurement.md#port-extension-and-fixtures): the **Port extension** switch; per port the delay, loss, the
  frequency of that loss and the DC loss, a length in m with a velocity factor as another way to enter the delay, and
  **Auto port n (open or short)**, which fits the port from the current sweep, sets the values, switches the extension
  on and shows the delay up to which the fit is unambiguous (`measure.extension.auto`); per port the fixtures — an apply
  switch, **↑** (apply earlier), a trash, the action (De-embed, Embed) and the file port that **Faces VNA** — and
  **Import .s2p to port n…** (`measure.fixture.import`, the file's name names the fixture). Its warnings show under the
  lists and in the provenance line. Settings are kept as the other layer 2 settings are. On streams that are no
  S-parameter stream, the **Transducers** section
  (doc/measurement.md#transducers): **+ Add factor** (a 0 dB loss across the window), **Import…** (a JSON or CSV file,
  `measure.transducer.import`), and one collapsible section per factor — its name, kind and point count, an apply
  switch and a trash — and inside: the name, the kind, a point table (frequency in an SI text field, factor in dB),
  **+ Add point**, **Export JSON** and **Export CSV** (`measure.transducer.export`). The chain's warnings show under the
  list and in the provenance line, which also names the factors; while the chain applies, the plots and the waterfall fit
  their level axis to the data and a line relative to the reference level is not drawn. Below it the **Ripple** section (doc/measurement.md#ripple-limits): **+ Add table** (up to eight tables), an
  **Import** button (`measure.ripple.import`), and one collapsible section per table — its name, a summary of readable
  labels (`T1 · Log mag · 2 bands`), a trash — and inside: the name, the trace (`T1`–`T6`), the format, one row per band
  (the edges in SI text fields of the frame's x unit, the max in the unit the report carries — the format's unit on a complex channel, the trace's channel unit on a real one — and a remove button; **+ Add band**
  adds a row) and **Export JSON** and **Export CSV** buttons (`measure.ripple.export`). **Stop on fail** applies to the
  limit lines only. A refusal shows as the chip's error; the computations stay in the server.
- **Trace layout** (tile setting `trace_layout`): a tile of the trace view has a layout switch in the plot's caption —
  **overlay** (every shown trace on one plot, the default) or **split** (one plot per shown trace, stacked, the same x
  axis and x zoom: the plots share the x scale, so zooming one moves the others). A horizontal drag that starts away
  from a marker zooms the x scale, and the zoomed window survives the frames that follow; a span or centre write, which
  gives the data a new window, refits the plot. The VNA views have no switch. The layout is stored with the tile layout.
  In the split layout the raw channels no non-blank trace sources are drawn on the first
  plot, a shown memory is drawn on every plot, and each plot draws the markers of its own trace — a marker with a
  `channel` on the plot its channel resolves to, a marker on a memory on every plot's memory line, a marker whose
  `trace_no` names a blank trace on the plot its fallback channel is drawn on, and a marker on a trace the tile does not
  show on no plot; with no trace shown the split layout
  draws on one plot what the overlay draws — the shown traces' channels and the appended raw ones. Every plot keeps its own level axis and follows
  the tile's Autoscale checkbox; a click on any plot places the active marker at the clicked x, keeping its channel and
  trace number.
- **Placing and dragging** (`src/TraceView.svelte`, `src/VnaPlot.svelte`, `src/VnaChart.svelte`): a click on the plot
  places the active marker at the clicked x — an already-fixed marker (`x` or `noise`) keeps its kind and moves its x, a
  tracking marker (`peak`, `min`, `next_peak`, `peak_left`, `peak_right`) becomes a fixed `x` marker there (a placed
  marker stops tracking), or a new `x` marker is added when the stream has none; dragging a marker along the trace moves
  it (its x follows the pointer, still fixed). A click on a marker makes it the active one and leaves it where it is.
  Only the primary button places and drags. A marker is easy to grab: the pointer within 8 px of it in x, at any
  height of the plot, drags it (of markers at one x the one nearest in y), the cursor shows `grab` over it and `grabbing`
  during the drag, and a drag that starts on a marker moves it instead of zooming. The click and drag work on every
  trace view, the VNA views included: a
  trace view's click keeps the marker's channel and trace number, and a new marker sits on the stream's default trace —
  in the split layout, on the plot's own trace — while a click on a VNA tile places on the tile's channel — the stream's first when the tile shows none — and sets a
  new marker's channel to it; a VNA tile draws the markers of its channel while the readout corner lists all of the
  stream's.
- **Context menu** (`src/PlotMenu.svelte`, entries in `lib/menu.ts`): a right click or the context-menu key
  (`Shift+F10`) on a trace view, a VNA view or a waterfall opens a `role="menu"` at the pointer, kept inside the
  window; the arrows, `Home` and `End` move, `Escape`, `Tab` or a press outside closes it, and the focus returns to the
  plot. Entries: Add marker here, Add peak marker, Delta marker here from the active one, Next peak left/right of it,
  Remove the marker under the pointer, Remove all markers; Centre here, Set start here, Set stop here and Centre on
  the active marker (only with a writable window parameter and an x axis in Hz; disabled with the reason without
  control); Autoscale on/off (trace view), Reset zoom, Export CSV and Save PNG. The waterfall and the time domain view
  draw no markers and offer no marker entries.
- **Keyboard** on a focused plot (`lib/keys.ts`, listed in the plot's tooltip): `←`/`→` move the active marker by one
  point and `Shift+←`/`Shift+→` by a tenth of the window, fixing it at the new x like a click; `↑`/`↓` add a marker at
  the next peak to the right / left of the active marker (Peak right / Peak left), which becomes active; `p` adds a peak
  marker, `n` adds a new `x` marker at the window's centre, `Delete` removes the active
  marker, `c` writes it to the centre, as the Markers chip's → Center (shown when the schema has a writable
  `spectrum.center` and the x axis is in Hz, disabled without control). A move, a peak placement or a delete sends the new settings with `measure.set`; layer 2 needs no control, so
  any client moves its own markers, and only the → Center and → Ref level writes need control. The items that
  need an active marker — the → writes, `c`, `↑`/`↓`, a move, a delete — are disabled when the stream has none.
- **Trace view**: every marker found is drawn on the plot as a triangle at its x and level with its name, an N dB down
  marker as a bar between its two crossings, a noise marker at its level with its density; complex channels are drawn at
  their magnitude in dB. Every measurement draws its geometry beside the trace (`lib/measure.ts`, `measurementArt`,
  painted by the plot): channel power, ACLR and CNR draw their channel bands — the channel, the adjacent channels and
  the carrier and noise bands — as shaded bands, OBW draws its edges as vertical lines, harmonics, TOI and the
  peak table draw the fundamental, the harmonics in the span, the tones, the IM3 products in the span and the peaks as
  small labelled markers, burst draws its threshold as a dashed horizontal line, shades its on-periods and marks the
  rise and fall 10 % and 90 % points, gate draws its two edges as vertical lines with the gated interval shaded, and
  AM draws Vmax and Vmin as two horizontal lines; the computations stay in the server. On a processed frame (a `measure` header with `traces`), the overlay draws one series per
  shown trace's delivered channel in its trace's colour (the colour slot is the trace number, doc/measurement.md#traces)
  and the raw channels it appends cycle the same six `--uplot-trace-n` colours, starting at the colour after the
  highest-numbered shown trace's and wrapping within the six, colour 1 when no trace is shown; the split layout draws one plot
  per shown trace. A trace's delivered channel is the frame's channel of the non-blank trace with that number, in the
  order of the header's `traces` entries — a shared source delivers two channels of the same id, so the position, not
  the id, ties a trace to its channel.
  A shown memory is drawn beside the live trace as a dashed line in its own colour with its name
  (MEM1–MEM4) when its x axis equals the shown frame's — the same check as the trace math's axis rule — and is not drawn
  otherwise; the plot container carries `data-memory` listing the shown slots, `data-series` counting the series it
  draws and `data-marker-pos` giving every marker's drawn point in canvas pixels (the specs drag a marker to it);
  a shown limit line (doc/measurement.md#limit-lines) is drawn as a dashed line in its verdict's colour — green while
  the newest frame's `limits` result passes it, red while it fails, grey while the frame carries no verdict for it —
  interpolated on the frame's x grid, the failing `ranges` thick and a diamond at `worst_x`; the overlay
  draws every shown line of the stream and the split layout the lines whose trace is the plot's; a relative line is
  drawn at its offsets from its reference (the browser draws the geometry — the verdict, the margins and the ranges are
  the server's), and a line whose reference the frame does not resolve is not drawn; under
  an applied math (`memory_math` with an empty reason) no memory is drawn and the plot's level axis
  scales to the result (a difference around 0 dB, not a level) instead of the device's fixed axis. A device trace whose
  master switch is off is not drawn raw either, on a frame the processor did not process. A marker on a memory
  is drawn on that memory's line when the memory is drawn; the readout corner lists every marker either way. The
  readout corner (`src/ReadoutCorner.svelte`, in the plot's top-right corner on the trace view and on every VNA view)
  lists each marker of the stream, one aligned line each in a grid of columns — the name (bold on the active marker),
  its x in the frame's unit with the prefix that keeps the mantissa in 1..999 and four decimals of it, trailing zeros dropped (`870,2` MHz, `100,6783` MHz; the input boxes keep the exact-decimal rule of `formatSI`), its level with one decimal (a complex value
  as magnitude in dB, the unit column then reading `dB ∠ 90,0°`), and then, per marker: the Δ of a delta marker
  (`Δ −2,5 MHz / −72,0 dB`), the two crossings and the bandwidth of an N dB down marker (`99,985 MHz – 100,015 MHz,
  BW 30 kHz`), the density of a noise marker (`−163,7 dBm/Hz`), and `⚠` with the warnings of a found marker — one line under the markers when every found marker carries the same warning, else on each line; a marker
  the frame did not find reads `not found — <warnings>`, and a stream without a marker on shows nothing at all — no
  `no marker` box. When the frame carries `measurement`, one line stands under the markers with its headline — the
  measurement's label, `value` and `unit` (`lib/measure.ts`, `measurementHeadline`) — a measurement without a value
  showing its warnings instead of a number; when the frame carries `limits`, one `Limits` line stands under the
  markers: the smallest worst margin of the evaluated lines with its unit (`−2,3 dB`), red while the verdict fails. The corner is
  pointer-transparent, so markers stay draggable under it.
- **Provenance line**: under every trace plot one compact line: the device's display name, the frame's time, its sweep
  (`device_sweep_count`, otherwise `sequence`), the layer-2 state — one segment per trace that processes, numbered:
  `T1 average 7/10`, `T2 max hold 12 of 14 sweeps`, `T3 view` (a view segment carries no count — its frozen count stays
  in the header entry), and a separate trailing segment `on device average`
  where the frame's `device_trace_mode` names one — each shown memory with its time (`MEM1 · 12:03:44`) and the calibration where present (the value of
  the parameter tagged `vna.calibration` in the provenance, `uncalibrated` when the frame says so, and each transducer
  that is on). A "Provenance" toggle button in the plot's caption adds the full provenance under it.
- The waterfall and every other view of the stream draw the processed frames, the frames the session receives.

## Workspace

The device screen is a workspace (`webui/src/Workspace.svelte`); the route `#/device/<id>` opens it on the tab that shows
that device, or adds a tab for it. The id is the session id of the current server run, `<plugin>_<serial>`, `<plugin>_<n>`
without a serial, with `_2` for a second device of the same id ([protocol](protocol.md#methods)); when the server has no open device with it, the page says "Device <id> is not open" with an
"All devices" button.

- **Device keys** (`lib/devices.ts`): a layout names a device by its address, which outlives a server run, and the
  workspace looks the session id up in `devices.list` (read at load and after every `device.closed`). A tile whose
  address is not open shows "Device <address> is not open" and an Open button (`device.open`, no error banner); the tile
  keeps its place and turns into the device's tile when it opens or reopens, under whatever id it got. The layout
  actions stay on the previous open device until that device closes.

- **Session store** (`lib/session.svelte.ts`): one `DeviceSession` per open device (created in an `$effect.root`, so no
  effect's teardown freezes its derived state) holds its schema, values, control,
  busy state, operations and frames; every tile and the device's card share it through a `SessionPool`, so
  the device is watched once (`device.watch` on the first panel). A session stays for the life of the page and the
  page never unwatches, so the server keeps the client's Layer 2 settings and memory slots while the user is elsewhere.
  Frames are asked for only while a tile draws the device; a card without one gets the values alone.
  A session whose device closed and opened again under the same id starts over, without the Layer 2 settings and
  memory slots the server dropped.
- **Views** (`lib/views.ts`, components bound in `src/view_components.ts`): a view has an id, a label and
  `accepts(schema, stream)`, decided from the stream's kind and channels, never from a device name. `trace` (label Trace,
  uPlot, `TraceView.svelte`) and `waterfall` accept a stream of kind `trace` that has channels, is no S-parameter
  stream ([VNA views](#vna-views)) and no view of IQ ([IQ views](#iq-views)). A device's offers are its
  streams through each view in turn; a tile's view select lists them. The device kind is a capability signature:
  the stream kinds and the tag namespaces of the schema (`trace:correction+spectrum`).
- **Layout model** (`lib/layout.ts`): a tab is a split tree of tiles; a tile is `{device, stream, view, settings}`, a split is
  `{dir: row | col, kids, sizes}` (sizes are weights), and a group `{tiles, shown}` holds several tiles in one place of
  the tree, one of them shown (Moving tiles below). A tab also keeps what each of its devices offers (`shown`) and its
  tree as arranged for other offers (`modes`). The workspace is `{version, tabs, active, defaults}` with a saved
  default tree per kind, kept as JSON under the `localStorage` key `rfb:workspace` and exported and imported as a file
  (`rfbench-layout.json`). Version is 3; a version 2 file (no groups) reads as it is, a version 1 file is migrated by dropping its tabs, whose
  session ids mean nothing in another run, and keeping its saved defaults; a file with a newer or missing version, or that is not
  JSON, is refused, and a tab whose tree is invalid is dropped.
- **Rail** (`webui/src/Rail.svelte`, `lib/rail.ts`, `lib/panel_prefs.ts`): the device panel. Hidden by default; the one
  ☰ button — always visible at the top left of the plot area — brings it. Unpinned it lies over the plots, and a press
  outside it or Escape hides it again. **Pin** puts it beside the plots, which shrink so nothing is covered; a pinned
  panel stays through presses on the plots and Escape and is open again after a reload; × hides either. A divider on its
  right edge sets its width (256 to 640 px, leaving the plots at least 220 px; 304 px by default and on a double click or
  Enter). Pinned state, width and the folded cards are kept under the `localStorage` key `rfb:panel`. Its top row holds
  the "All devices", Pin and × buttons; below it the General card comes first — the colour
  scheme segment (Auto, Light, Dark), the layout presets and the layout actions ("Save as default for this kind", "Reset", "Export",
  "Import", the notice of one) — then one card per open device, also one no tile of the tab shows, in the server's list
  order, and a card with only its name and an Open button for an address the tab names that is not open. The open devices
  are read again each time the panel opens. Open devices have
  different colours (up to six) and each keeps its colour while it is open, over a reload too (`localStorage`), and a card and a tile header show a red `output on` mark while a parameter tagged
  `generator.output` is true. Nothing is device-specific: the chips and the buttons
  come from the schema and its tags. The card column scrolls on its own
  when the cards need more room than the screen has, so the page itself never scrolls.
- **Tiles**: every tile is a view only. Its header (a tile whose device is not open has a
  plain device select instead, see Device keys above): the device list — a button showing the readable display name
  (ellipsized when long, the full name on hover) with a ▾ arrow; pressing it opens a popup that lists the open devices
  by their display names and points the tile at the chosen one, and a press outside it or Escape closes the popup again,
  Escape returning the focus to the button — then the view select, the export actions (below), split side by side, split
  stacked, maximize or restore (also Alt+M) and close; the last tile of a tab cannot be closed. A press, focus inside or
  Alt+1 … 9 focuses a tile (a group counts as one, its shown tile); the focused tile (blue border) is the device the layout actions and Alt+R/Alt+S act on, and
  its card rings — the ring, with a scroll into view, is the only mark of the active device. Pointing a tile at another
  device keeps its view when that device offers it. A maximized tile is the only one mounted, so the others do not draw.
- **Moving tiles** (`lib/layout.ts`, `src/tile_drag.ts`, `Workspace.svelte`): a tile drags by its title bar or its
  number (not by the bar's buttons and selects), after 5 px of movement. Over a tile the drop zone shows before the drop:
  a side (the nearest one outside the middle half) splits that tile there, the middle joins the two into a group; a tile
  dropped on a workspace tab becomes a new column of that tab, which opens. Escape, a drop elsewhere and a drop that
  would change nothing leave the layout. The only tile of a tab and a maximized tile do not move.
  A **group** is one place of the grid with a strip of tabs, one per tile (view and device). Only the shown tile is
  mounted, so only it draws and is watched. A tab drags out like a tile, reorders inside its strip and closes on its own;
  the arrows step through the strip. A group of one is a plain tile.
  Without a pointer: the tile's number (Alt+G for the focused tile), a right click on the title bar or a tab, and the
  plot's context menu list Move left/right/up/down (beyond the neighbour on that side, else along that edge of the grid),
  Group with each other place, Move tab left/right and Move to tab. Alt+Shift+arrows move the focused tile. The focus
  stays with the moved tile.
  Each tile is mounted once and its element moved into its place, so a move keeps the plot's zoom, markers and history;
  only a tile that a group hides is mounted anew when shown again.
- **Tile exports** (`lib/export.ts`, `lib/screenshot.ts`): the header's export actions are all client-side — the
  browser holds each frame's decoded data, so no server method is involved and every file downloads through a Blob.
  Their name is `<device>_<stream>_<yyyymmdd-hhmmss>` with the extension, filesystem-safe: every run of characters
  outside `[A-Za-z0-9._-]` in the device's display name reads as one `_`, and the time is the frame's UTC time.
  **Export CSV** — a tile showing a trace view, a spectrum or an S-parameter stream; disabled with its reason until a
  frame arrives, or when the frame has no data columns (2-D channels, or a time-domain view without the server's
  transform) — writes the frame on screen: a `# ` comment block naming the device, the stream, the frame's UTC time and
  the settings its provenance carries (`sweep.center`, `sweep.span`, `rbw`, …), then one row per point. The x column
  heads `frequency_Hz`, or `time_s` in zero span and on a time-domain view (`distance_m` when it shows metres), and
  then one column per trace the plot draws and each shown memory trace heads `<name>_<unit>` in the unit the plot
  shows: a layer-2 trace by the trace number the UI shows (`T1_dBm`, `T2_dBm` — two traces can share one source
  channel, and their columns are named by their numbers), an unprocessed frame's channels by their ids, a memory
  trace by its slot (`MEM1_dBm`), a VNA tile's channels in the format shown (`S11_dB`, `S11_deg`, `S11_ns`; the Smith
  and polar charts, whose plane carries no scalar unit, the raw `S11_re`/`S11_im`), a memory line prefixed with its
  slot (`MEM1 S11_dB`). Numbers are comma-separated with a `.` decimal point, no thousands separator: a raw float32
  value writes as the shortest text that reads back as the same float32 (`toPrecision` from one to nine significant
  digits until `Math.fround` of it equals the value), a computed value as its plain `String`. **Export Touchstone** —
  an S-parameter tile — writes the frame's raw complex data as layer 2 delivered it, not the display format, as
  Touchstone 1.1: the browser holds the frame after smoothing, a time gate, memory math and averaging may have
  changed it, so behind the `!` comment naming the device and the time, `!` lines name the processing that is active —
  `! port extension <ports>`, `! fixtures <list>` (both from the frame's provenance, so only when they went into the
  data), `! smoothing <n> %`, `! time gate <start>..<stop> s`, `! memory math <slot>`, `! averaging <n>` — then the option
  line `# Hz S RI R 50`, one line per frequency with the re and im of every parameter. The file is `.s2p` in the
  spec's column order S11 S21 S12 S22 when the frame holds all four S-parameters, `.s1p` with the one reflection
  channel when the frame holds one on a Hz x axis (a one-port file holds one column; the transmissions of such a
  frame are left out, and the tooltip names them), and otherwise — or when the x axis is not Hz — the action is
  disabled with the reason in its tooltip and its accessible label: the channels the frame lacks, or the axis's unit.
  **Save PNG** — every tile — composes the tile's plot canvases onto one canvas at their on-screen sizes with a
  header line, the device name, the stream and the UTC time (each waterfall of a stream with several channels under its
  channel's name), and under the plot the tile's DOM texts as lines — the
  provenance line, the waterfall's frequency-axis end labels and colour-bar range, the badges (the plot's and the
  `uncalibrated` one), the readout corner's lines — the markers, the measurement headline, the Limits line and the
  warnings — in the current theme's colours.
- **Control per device**: control belongs to the device's session, so every tile of a device shares it. Each card
  carries its own control button, Run/Stop and Single and acts on its own device whatever the focus is; a write from a
  card goes to that card's device. Tiles of a device this client controls show an "in control" badge and the card an
  "In control" mark; no other chrome names the active device.
- **Dividers** (`src/Divider.svelte`): between two neighbouring tiles, between the plots of a split trace view and between
  the waterfalls of a tile with several channels, a `separator` is dragged with the pointer or a finger or, focused, moved
  with the arrow keys (2 % a step, 10 % with Shift); a double click or Enter makes the parts beside each other equal. A
  move never takes a tile below 220 × 150 px (a nested split below the sum of its tiles'), a split plot below 80 px or a
  waterfall below 120 px. The sizes are kept with the layout and the tile settings. When the tiles
  need more room than the area has (`minSize`), the grid scrolls inside its area; the page does not. Below about 1400 px a
  2×2 grid still fits, a row of six tiles scrolls.
- **Presets**: the General card of the rail holds 1, 2 side by side, 2 stacked, 1+2 and 2×2, built for the focused tile's device from its offers (repeated when
  a preset has more tiles than offers) and replacing the whole tab. "Save as default for this kind" keeps the active tab's
  tree under the kind; a new tab or Reset (the active tab) starts from the kind's saved tree pointed at the focused device, or
  from preset 2×2 when the schema has an S-parameter stream ([VNA views](#vna-views)) and preset 1 otherwise. A tab's title is the display names of its devices; a tab may mix devices.
- **Tabs** above the grid: select, close (not the last) and `+` (new tab with the start layout of the focused device).
  Tabs, sizes, views and tile settings persist per browser.

## VNA views

Views of an S-parameter stream (`lib/vna.ts`, `VnaPlot.svelte`, `VnaChart.svelte`). A stream is one when it is a
`trace` stream whose channels are all named by the `tag_value`s of the choices of the schema's `vna.parameters`
parameter (`s11,s21`, …); nothing else about the device is looked at.

- The views, in preset order: `vna_logmag` Log mag (20·log10|S|, dB), `vna_smith` Smith, `vna_magphase` Mag + phase
  (magnitude on the left axis, phase on the right), `vna_vswr` VSWR ((1 + |Γ|) / (1 − |Γ|), axis 1 to at most 10),
  `vna_returnloss` Return loss (−20·log10|S|, dB),
  `vna_phase` Phase (degrees, wrapped to ±180°, or unwrapped with the Unwrap checkbox — which then draws the server's
  unwrapped phase from the frame's `unwrap` header, doc/measurement.md#group-delay), `vna_polar` Polar (|S| and
  angle), `vna_delay` Group delay (the server's group delay from the frame's `delay` header — the slope of the unwrapped
  phase over the stream's aperture, doc/measurement.md#group-delay — and, for a frame that carries none (layer 2 did not
  process it, or a memory stored before delay travelled with it), the
  browser's −dφ/dω over ±2 points; in ns; the axis spans the points
  within 30 dB of the channel's peak, so the noise outside a filter's pass band does not swamp it), `vna_time` Time
  domain (the server's transform from the frame's `time_domain` header, doc/measurement.md#time-domain — the browser
  computes none of it, so a frame whose mode is `off` draws an empty plot; the x axis is the server's time grid in s or,
  with the **Distance** checkbox, its distance grid in m of the drawn channel's kind, the reflection grid for S11/S22
  and the transmission grid for S21/S12, and the y is the response linear for a low-pass or linear with a **dB**
  checkbox for a band-pass; the gate's interval draws as two vertical lines with the kept band shaded in the trace's
  colour and a notch in amber, and the distance-to-fault list as labelled dashed lines whose labels clamp into the plot
  on a background box, their rows starting below the badge row while a corner badge stands; a refused transform reads
  its reason as the view's empty-state text under the plot and lists its warnings in the readout corner). So the 2×2 preset
  of a network analyzer is S11 log mag, S11 Smith, S21 mag + phase, S11 VSWR, and a kind with an S-parameter stream and
  no saved default starts from it (`startPreset` in `lib/views.ts`).
- Each tile has a Channel select, kept in the tile's settings (`channel`, and `unwrap`): one channel, or All on log mag,
  return loss, phase, VSWR, group delay and the time domain. Without a setting a tile shows the first reflection (S11),
  and Mag + phase and Group delay the first transmission (S21). A tile draws the first delivered channel of its id, also when a processed frame
  delivers several of them — the positional trace tie and the overlay/split switch are the trace view's.
- The cartesian views are uPlot plots with the trace view's axis sizes and colours; the dB axis rounds out to 10 dB,
  the unwrapped phase to 90°, so the axes do not move from frame to frame. A drag that starts away from a marker zooms
  the x scale and the zoomed window survives the frames that follow; a drag that starts on a marker moves the marker
  only (a span or centre write, which gives the data a new window, refits the plot).
- Smith and polar are drawn on a canvas at the device pixel ratio, in the `--uplot-*` colours of the scheme: the Smith
  grid has the resistance circles and reactance arcs 0.2, 0.5, 1, 2, 5 normalised to Z0 = 50 Ω, labelled on the real
  axis and the rim; the polar grid has |S| circles every 0.2 and angle lines every 30°. A dot marks the sweep's first
  point.
- Under every view a readout line shows the point under the cursor: the frequency and the values on the cartesian
  views, the frequency and Z = R ± jX Ω (Smith) or |S| ∠ angle (polar) of the trace point nearest to the cursor. The
  markers of the stream (doc/measurement.md#markers) are drawn on the cartesian views as a vertical line at their
  frequency with their name at its top and on the Smith and polar views as a dot at their point, can be placed and
  dragged as on the trace view, and
  the readout corner lists them beside the cursor readout — a marker reads the server's point formats in its tile's
  format (doc/measurement.md#vna-formats): dB and phase in degrees on log mag, the return loss in dB on return loss,
  degrees on phase, the ratio on VSWR, the delay with its SI prefix on group delay, Z = R ± jX Ω on Smith and |S| ∠
  angle on polar — a Smith tile's readout select offers R + jX, |Z|, G + jB and |Y| (tile setting `readout`) —; the browser computes none of
  these — a frame that carries no formats shows an em dash in the corner. A marker on a memory is drawn on that memory's line when the memory is
  drawn; the readout corner lists every marker either way. A shown memory is drawn beside the
  live trace in every view — a dashed line on the cartesian views at the tile's channel's format, a second trace on the
  Smith and polar views, in its own colour with its name — when its x axis equals the shown frame's, and is not drawn
  otherwise or under an applied math; the cartesian views draw the result (data / memory) like any complex channel.
- The stream's limit lines draw as dashed strokes in the verdict's colour on the views whose format matches the line's
  format — log mag, phase, SWR and group delay; mag + phase, Smith, polar and return loss draw none — and only on tiles
  that show the channel the line reads; the ripple tables as filled brackets between their band edges with the table's name on the views
  whose format matches the table's, and only on tiles that show the table's trace channel. The drawn lines
  and bands join the axis ranges, and a line or band whose format no view shows still gives its verdict on the badge —
  and, for a line, in the readout corner (doc/measurement.md#limit-lines, #ripple-limits).
- The card's Bandwidth chip holds `vna.if_bandwidth` with the analyzers' RBW.
- Calibration: the card's state chip shows the type and ports of `vna.calibration` (`SOLT 1,2`, `no calibration` without one,
  `uncalibrated` while the last frame has that flag set) with the whole label as its tooltip, and `calibrating…`
  during a run of this window; the header of every tile whose last frame has `uncalibrated` set shows an
  `uncalibrated` chip.
- Calibration dialog (`src/CalibrationDialog.svelte`, pure parts in `lib/calibration.ts`): the chip opens it for a
  VNA the server can calibrate (the tags of [protocol.md](protocol.md#calibration)). **Calibrate with** picks the
  calibration module or a manual kit; a manual calibration under way shows the latter. With a module: Module (the open devices whose
  schema is a calibration module's; with none it lists the discovered, unopened modules, each with one button that opens
  it and picks it, or says how to open one), coefficient set, one selector per VNA port
  (`Unused`, `Auto`, `Port n`), stimulus level (empty: the server's), the module's temperature with an override while it
  is not stable, the VNA's sweep (shown only), the control of both devices, Start, **Detect ports**
  (`calibration.detect`) or Abort with the progress, the detected ports with their deviations, an alert when the server could not put the devices back (after a success, a failure or an abort; the
  status strip says it too), Save (downloads the file), Load file, Load saved copy (a file of another VNA loads only after
  "Load anyway") and Clear. A port assigned twice and nothing assigned are refused in the dialog; every other refusal
  is the server's text. The run belongs to the VNA's session: Escape or Close leaves it running, the card's status
  strip shows it too, and reopening shows it. Another client's run does not report progress; the dialog says that
  another client controls the device.
- Manual kit (`src/ManualCalibration.svelte`): the VNA ports (check boxes), a kit per port (`Ideal kit` or one of the user's) and
  **Start manual calibration**; then one row per step with what to connect where, **Measure** or, once done, **Repeat**,
  the done mark, the progress with **Abort**, **Solve** (enabled when every step is done) and **Cancel calibration**.
  It needs control of the VNA only, no module. The session is the server's (`calibration.manual` events), so it is shown
  again after the dialog or the page was closed, with why it ended when the server ended it.
- Kit editor (`src/KitEditor.svelte`, pure parts in `lib/kit.ts`), opened by **Edit kits…**: per standard the model's
  fields with their printed units (empty: ideal) or a Touchstone file; **Save kit**, **Delete kit**, **Export** and
  **Import…** of a kit as one JSON file.
- Tests: `lib/calibration.test.ts`, `lib/kit.test.ts`; `e2e/calibration.spec.ts` on its own server (port 18600) with `sim:vna` and
  `sim:ecal`: detect and run, the chip, save, clear and both loads, the forced load, abort and reopening, the refusals,
  the unstable override, no module and another client's control, and a manual calibration with an own kit, a reload, a
  repeated step, a held setting and Cancel. `lib/vna.test.ts` (the stream test from the tag, the default channels, dB and phase, unwrap across ±180°
  either way, the group delay of a linear phase, VSWR, return loss, Γ to Z and back, every point of constant R or X on its circle,
  the nearest point, the axis ranges, the time domain view's x grid from the server's time or distance grid and its
  response linear or in dB, and the time boxes' rule — metres from the view's Distance switch, the round trip or the
  one-way delay from the shown channel's kind); `e2e/vna.spec.ts` on its own server (port 18400) with `sim:vna`: the 2×2 preset
  a fresh VNA opening in the 2×2 preset with every view drawing (non-blank canvas), a channel and a view per tile with Unwrap, a window write reaching every
  tile, the card chip and the tile chips of an uncalibrated and a calibrated device, the Smith readout, and the
  screenshots `test-results/vna-1920x1080.png` and `vna-1366x768.png`; `e2e/vna-time.spec.ts` on its own server
  (port 19120) with `sim:vna` on a harmonic grid: the Time domain view of S21 in band-pass peaking between 120 ps and
  10 ns, the gate's first tick seeding a valid interval around the peak so the GATED badge shows, an invalid gate
  reading its reason on the view with no badge, the gate on around the peak leaving the Log mag view's pass band within
  1 dB in band, and the cable loss on S11.

## Tests

- Vitest, in `webui/src/lib/`: `format.test.ts` covers `parseQuantity` (every example above, including the
  case-insensitive prefixes `1g`, `1G`, `1 GHz`, `1ghz`; `m` as mega in a `Hz` unit and as milli in another; the
  message of text that is no quantity — `not a number` or `unknown unit `x``; a prefix on a `dB` unit is invalid),
  `formatQuantity` (every example above; at most 4 significant digits when a read-only display asks for them, at most
  6 for the field's own text), the decimal comma of the parse (`1,1g`, `868,5M`, `0,12`), `formatSI` (every example of
  the SI rule above, the tie to the larger unit, the mantissa of at least 1 preferred), `formatParts` (the other units
  split into mantissa and scaled unit) and `commaNumber` (the comma and the U+2212 minus), `formatReadonly` and
  `outcomeText` (a `coerced` outcome shows the applied value in the
  read-only form, a `rejected` one the plugin's message),
  `layout.test.ts` the split tree (split, close, resize clamping, minimum sizes, presets, retargeting, mode switches, tab titles) and the
  versioned JSON (round trip, refusal of a wrong or newer version, invalid tabs dropped), groups and moves (side and
  middle drops, no-op drops, leaving and reordering a group, neighbours, another tab), `views.test.ts` the registry's
  `accepts`, the offers and the kind signature, `workspace_store.test.ts` the localStorage entries, `axis.test.ts` the held axis
  ranges (complete and partial sweeps), the default and manual ranges, the clip signs and the panel preferences,
  `rail.test.ts` the rail's cards (one per open device in the server's order, the
  not-open addresses of the tab after them), the state chips and the position chip of the `device.position` tag (the label of
  the fix value with the satellite count, the label alone without a satellite count, no chip while no fix is
  valid or for a schema without the tag), `session.test.ts` the
  pool (one watch for several panels, unwatch after the last and none for a closed device, frames per stream,
  control, the Run/Stop parameter and Single action from the tags, the busy text: the countdown while `until` has an
  end, the event's note — `waiting for trigger` — while `until` is null and the note is not empty, and plain `busy`
  when a null `until` carries no note), `devices.test.ts` the address-to-id lookup and the
  order of the list, and
  `measure.test.ts` layer 2 (the marker names, next peak and N dB down from the newest marker, the new kinds min, peak
  left, peak right and noise added relative to the active marker, the click and drag placement of a fixed `x` marker,
  the layer-2 label —
  one numbered segment per processing trace —, the provenance line with calibration and transducer, the readout corner
  lines — the SI x and level with the comma and the minus, the complex value as `dB ∠ phase°`, the Δ of a delta, the
  crossings and BW of N dB down, the noise density, the warnings and not found —, the device traces from the schema
  (`devTraces`, the detector per channel), the section summaries — a device trace by its readable mode, detector and
  average count, a server trace by its mode, count and math (`Ta − T2`, `Ta + T2`, `Ta − MEM1`), a marker by kind,
  place, delta and off, a memory slot by its time and source trace —, the adopted `measure.set` marker answer, the
  measurement list with each one's settings fields, the result table rows per kind, the headline and the plot geometry
  (`measurementArt`) of a frame's `measurement`, the frame's `math_reason`, the trace settings — the six default
  traces, a trace's mode, source and count edits, the
  shown traces toggled per session, the marker's trace number and trace select —, the
  memory settings — the shown slots toggled per session, the file of a stored slot kept per
  session and stream, the marker's trace select, the provenance line's memory part
  —, the limit lines — the new line's id and defaults, the summary, the point sampling with its lin and log
  interpolation and the relative offsets —, the S-parameter formats — the corner's y in each tile's format from the
  server's point formats, the symbols for the infinities and NaN, the em dash for a frame that carries no formats, the
  ripple table's next id, summary and tooltip — and the settings sent whole per stream), `keys.test.ts` the keyboard map (the moves by one point and a tenth of the
  window with Shift, peak right and left with up and down, `p` and `n`, `Delete` and `c`, nothing without an active
  marker, and the help line), `plot.test.ts` the level-axis helpers (the two tags → the range, or null when a tag is missing; the stable fallback axis
  rounds a frame's range out to whole 10 dB steps and is null for an empty frame), `badges.test.ts` the badge state machine (OVLD and the input badge hold for 1 s after the last flagged frame, a flickering overload keeps the badge on, the state is emitted only on change, the `limits` and `ripple` verdicts show without a hold), `waterfall.test.ts` the waterfall helpers (the colour index with clamping below and above the axis, the max resampling,
  the window key, the tile settings with their defaults and limits, the palettes, the row ring of the cursor's readout,
  the canvas cell under a pointer, the frequency a column marks — the x of the bin its maximum came from — and the
  readout's text),
  `groups.test.ts` the
  chip mapping (the schema group id wins over the tag, an `auto_of` switch follows its target, the residual goes to
  Setup, a chip the schema leaves empty is left out, the chip order, and the chips of the plugins' golden schemas),
  `coverage.test.ts` that everything in the golden files of `lib/fixtures/` has a control or a reason
  ([conventions](development/conventions.md#the-core-and-the-web-ui)), `rendered.test.ts` which parameters are in force
  (`applies_when`), `name.test.ts` the display name (label with the
  short serial, no suffix for a label that holds the serial, a label alone, a serial alone, the fallback) and the device
  colours, `discovery.test.ts` the discovery schedule on fake
  timers (one call at a time, the next one an interval after the previous ended, a failed call keeps the schedule, and
  nothing runs once the list page is left), `panel.test.ts` the schema-to-panel-model mapping (one section per group in
  schema order, groups nested by parent, a control per type, choices as select options, auto
  switches, sliders (allowed and 1-3-10 stops, whole numbers for an integer), an action's prompt and flags, text
  conversion with the snapping of a value into its `allowed` list) and `protocol.test.ts` the protocol client (hello
  first, answers matched with their request, an error answer rejects the request's promise, events reach the subscribers
  of their name even when one handler throws, binary frames, the perf counters behind the flag), `export.test.ts` the
  tile exports (the CSV text — the comment block, newline-safe, the x header per unit, one column per shown trace named
  by its trace number and each shown memory, two traces on one source getting columns of their own, the hidden trace
  and the applied math's memories left out, the VNA formats in dB, degrees, ns, the
  unitless VSWR and the raw re and im of a Γ-plane chart with its first-memory rule, the cartesian memory columns and
  their suppression under an applied math, the time domain view against the
  server's grid in seconds, metres and linear, the raw values' shortest round-trip text —, the CSV plan's columns and
  its no-data reason, the Touchstone
  plan and text — s1p with the transmissions it leaves out, s2p in the spec's column order whatever the frame's
  channels order is, the refusal naming the missing channels or a non-Hz x axis, the processing lines appearing exactly
  when each processing is on and standing in the header — and the file name, filesystem-safe).
- Playwright, in `webui/e2e/`: `panel.spec.ts`, on `sim:analyzer` — typing `100M` into Center shows `100` MHz in the
  field's box and unit column and sends 100000000; typing `1,1g` reads back `1,1` GHz; typing `1g` into Stop sets the
  window's stop to 1 GHz; typing `abc` shows the message
  beside the field and sends nothing; an RBW outside the ladder snaps to its nearest step and the auto switch makes the
  box read-only; a span write with RBW auto on
  shows the recomputed RBW in the field; `self_test` runs with its
  progress and is cancelled; a mode change rebuilds the panel and back; a second context sees the first's changes, is
  read-only and cannot take control; the control survives leaving and re-entering the device screen. `plot.spec.ts` —
  a span write moves the x axis to the new window and the plot ends fresh; an 8 s sweep shows a busy countdown that
  decreases; the plot's y range (`data-y-min`/`data-y-max`, as `data-x-*`) equals `ref_level − display_range … ref_level`,
  follows a write of `ref_level`, and the Autoscale checkbox changes it; a write of `unit.power` `dBµV` in the Amplitude
  group moves the reference-level field to its converted value in `dBµV` and the y axis label (`data-y-unit`, the shown
  frame's channel unit) to `dBµV`, and `dBm` moves them back. `waterfall.spec.ts` — the "2 stacked" preset shows the canvas aligned to the plot area, rows fill it with more than one colour, a
  reload keeps it, the "1" preset hides it, a span write clears it, the Display popup sets rows, palette and scale and a
  reload keeps them, and the screenshots `test-results/waterfall-light.png` and `-dark.png` are made; on the sim with its
  second trace enabled, one labelled waterfall per channel at equal heights, a tile too short for them keeping the
  minimum height per waterfall and scrolling, both filling with colours, the cursor readout naming the channel it stands
  on, naming the true level of a pixel clamped outside the scale and keeping the same level over a stopped row when the
  palette changes, and the screenshots `test-results/waterfall-channels-light.png` and `-dark.png`;
  `multi.spec.ts` — on its own server with three sims (`sim:analyzer`, `?seed=2`, `?seed=3`): every preset on each device;
  every open device has a card, also one no tile shows, and each folds on its own, a write and control per card and a write
  that reaches only that card's device, the ring that follows the focused tile; Run/Stop, Single and Alt+R per card with
  the last frame kept (waterfall rows stop growing while the other device's go on), the disabled buttons without control
  and their absence in the sim's iq mode; the rail hidden over a reload with the ☰ bringing it back; maximize, close and reload; closing a device
  under its tiles and Open; a server restart that swaps the ids of the stored layout's devices, a restart with no device
  open and a version 1 layout in storage; the order of the discovery and open lists over reloads and discovery rounds;
  the device popup that closes on Escape with the focus back on its button; the "All devices" button; and the whole
  focus, control and Run/Stop scenario three times in a row. Every test fails
  on a console error, a page error or an error banner. `workspace.spec.ts` — every preset builds its tile count; 2×2 draws in every tile; dragging a divider changes the sizes
  and stops at the minimum; a focused divider moves with the arrow keys; maximize and restore; close (the last tile stays);
  split; a reload keeps tabs, layouts and sizes; a tab mixing the sim with a second sim device (`sim:analyzer?seed=2`, opened by
  the spec); the focused tile rings its card and a chip opens its fields there and only there; the saved default of a kind starts new tabs and Reset returns to it;
  export and import of the layout file and refusal of a wrong one; at 1366×768 six tiles keep their minimum width and the
  grid scrolls; screenshots `test-results/workspace-1920x1080.png` and `-1366x768.png`; `drag.spec.ts` — a drop on a side and on the middle with the zone shown beforehand,
  a tab dragged out, reordered and closed, Escape and drops that change nothing, a moved plot not mounted anew, groups
  over a reload, a drop on a workspace tab, and moving and grouping by keys and menus with the focus kept;
  `responsiveness.spec.ts` runs the sim at its
  fastest stream (~100 frames/s) and asserts a Center write shows within 200 ms and that the plot redraws at most once per
  animation frame with the newest frame only; `softkeys.spec.ts` checks the rail and the chips: the rail is hidden by
  default and the ☰ brings it as an overlay over the plots, an outside click or Escape hides it again, several chips stay
  open side by side, the same chip and Escape close them (Escape closing the chips
  first, the last opened first, and leaving the rail standing), there is no Details chip, the page has no vertical scroll at 1280×800,
  the card's status strip shows a running operation with every chip closed, and a chip with more fields than fit
  scrolls in the rail instead of on the page; `axes.spec.ts`, on its own
  server — the page's socket is routed through the spec, which changes level and phase slope from sweep to sweep: no axis
  of the spectrum, the split plots, the waterfall or any VNA view moves, clipped data is marked, partial sweeps settle
  once, and a range set on an axis (fields, wheel, drag, keys, context menu) is kept and reset; `dock.spec.ts` the pinned
  panel and its width over a reload and the dividers' double click; `measure.spec.ts`, on its own server (port 18550) — an average of 20 narrows the noise spread to under half, a max
  hold is at or above every plain frame of its window, the Measure chip's channel power shows its value in `dBm` and
  follows its Start/Stop fields, each measurement selected shows a value, the channel power in a narrow window is
  within 0.5 dB of the sim's tone level, and the screenshots `test-results/aclr-*.png`, `obw-*.png` and
  `harmonics-*.png` are made at 1920×1080 and 1366×768 with the Measure chip open, a marker that does not track
  stays at its frequency, a window change restarts the
  layer-2 hold and the 2×2 preset shows the readout corner in both trace tiles;
  `markers.spec.ts`, on its own server (port 18650, `sim:analyzer` and `sim:vna`) — three added markers chain onto
  three different peaks (detector `sample`) and Clear all empties them, a marker section carries its kind, trace, delta
  reference, track and peak functions, a click places the active marker and
  a drag moves it (fixed, out of window in a narrower window), a drag grabs a tracking marker far below its point and turns its
  tracking off, the → Center write moves the sim's centre, the
  keyboard moves the marker one point and `p` places it at the peak, the readout corner lists every marker one aligned
  line each and shows nothing without one, the noise marker reads about
  −164 dBm/Hz, and a marker on the sim VNA's S11 reads its complex value;
  `traces.spec.ts`, on its own server (port 18850, `sim:analyzer`) — the Traces chip opens with the device's trace
  section and the add button, the added server traces carry their trash and settings, a server trace with `Ta − MEM1`
  over a stored memory shows its reason when the memory is cleared, a stored memory is shown and hidden with its
  switch, and the device's second trace joins as a device section whose enable switch writes; the split layout stacks
  the shown traces with the same x window;
  `lost.spec.ts`, on its own server (port 18900), stops the server under a sweeping `sim:analyzer` and under the
  devices page: the banner, the frozen screen that still exports, and Reconnect once the server is back;
  `spectrum.spec.ts`, on its own server (port 18700, `sim:analyzer` in iq mode) — the computed spectrum in a tile, its
  window and RBW from the Traces chip, and the waterfall;
  `iq.spec.ts`, on its own server (port 18760, `sim:analyzer` in iq mode with AM, FM and PSK) — the views over time, the
  constellation and their settings;
  `memory.spec.ts`, on its own server (port 18750, `sim:analyzer`) — the memory sections of the Traces chip:
  a stored memory is drawn beside the
  live trace (the provenance line names it and the plot container carries `data-memory` with the shown slots), a memory
  saved and loaded back keeps its place, a load of a file that is not a frame shows the refusal, and a trace math whose
  memory does not match the frame shows its reason under the Math select;
  `control.spec.ts` — two tiles of one device: take control from the card, write RBW there, both tiles follow; a mixed
  tab: the ring follows the focused tile and control stays on its card; `obw-edges.spec.ts`, on its own server (port
  18559) — the OBW's edges reach the canvas as vertical lines;
  `kinds.spec.ts`, on its own server (port 19200, `sim:ecal` configured) — the choices an S-parameter stream and a zero
  span offer, the calibration module opened from the dialog, the control panel of a device with nothing to plot and the
  tiles of each mode after a mode switch, the text of an empty plot and the context menu; `lib/data_kind.test.ts` and
  `lib/menu.test.ts` cover the tables behind them;
  `zero_span.spec.ts`, on its own server (port
  18450) — the sim analyzer in zero span shows a time axis from 0 to the sweep time and a marker reads seconds;
  `zero_span_measurements.spec.ts`, on its own server (port 19110) — the Measure chip's select lists the zero-span
  kinds on a zero-span view, the AM depth reads the sim's envelope at 50 % ± 2 % with its modulation frequency at
  100 Hz ± 2 %, and the burst measurement shows a value on the same signal;
  `badges.spec.ts`, on its own server (port 18950) — the sim's overloaded frames show the `OVLD` badge and it clears
  when clean again, and the input warning shows the amber `INPUT` and the red `INPUT MAX` badges with the level and
  the maximum in their tooltips, with the screenshots `test-results/ovld.png`, `input-near.png` and
  `input-over.png`;
  `limits.spec.ts`, on its own server (port 18970, `sim:analyzer`) — the Measure chip's Limit lines section: an upper
  line under the sim's tone shows the `FAIL` badge and draws the line, moved above the tone the badge shows `PASS`, an
  imported CSV file appears as a line of the list, and stop on fail stops the sweep and says which line failed;
  `transducers.spec.ts`, on its own server (port 19130, `sim:analyzer`) — the Measure chip's Transducers section: an
  added factor is named in the provenance line, a table covering part of the window warns, and an imported antenna factor
  turns the axis into dBµV/m, with `transducers-light.png` and `transducers-dark.png` of the plot, and edited factors
  move the axis while a leading gap leaves Autoscale a finite range;
  `deembed.spec.ts`, on its own server (port 19170, `sim:vna`) — an imported fixture warns until all four S-parameters
  are measured, and the Touchstone export names it and the port extension;
  `vna-formats.spec.ts`, on its own server (port 18980, `sim:vna`) — smoothing flattens the drawn log magnitude, a phase
  limit line shows its `FAIL` and its `PASS` badge, a ripple band shows its bracket (`data-bands`) and the `ripple`
  badge's result and loses the bracket in another format, the marker reads its impedance in the Smith chart's corner,
  and the screenshots of the 2×2 scene — phase limit, ripple band, smoothing on, the Data and Limit lines sections open —
  at 1920×1080 and 1366×768;
  `scheme.spec.ts` switches the colour scheme (auto, light, dark) in the General card of the rail and checks the choice
  survives a reload; `sim.spec.ts` checks the list: the sim row appears without a click, its row shows the display name,
  the card's heading is the display name with the session id as a tooltip, and Close on an open device takes its row out;
  `export.spec.ts`, on its own server (`RFBENCH_PORT` + 100) — the analyzer tile's CSV download: the comment block, one
  column per drawn trace named by its trace number, the x range against the plot's up to its display prefix and one
  value against the marker
  readout; the VNA tile's CSV in the format shown and its Touchstone — `.s1p` from the forward channels, `.s2p` once
  all four S-parameters are measured, the raw re and im against the marker's magnitude and phase — with the sweep
  stopped first, so the readout and the files hold one frozen frame; and the PNG
  screenshots of the trace and the waterfall tiles, at the canvases' on-screen sizes and with ink inside the plot
  rectangles and in the text band under them: the decoded PNG's pixels against its background.
- `webui/e2e/manual/device-panel.ts` makes the design screenshots by hand; it is not part of CTest.
- The protocol client and the plots keep debug marks behind `window.__rfb_perf` (off by default: no flag, no measurement);
  they time the decode and the plot per frame and count the redraws, which the responsiveness test reads to assert the
  redraw rate.
