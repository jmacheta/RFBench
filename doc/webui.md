# Web UI

The web UI is a browser application in `webui/`, served by `rfb serve`. It talks to the server only through
[the protocol](protocol.md) and knows nothing about particular devices: it renders whatever schema a device sends.

## Stack

- Svelte 5 with TypeScript, built by Vite into static files (owner decision, 2026-12-09).
- Plots: uPlot (canvas, fast for traces of tens of thousands of points).
- Tests: Vitest for units, Playwright with headless Chromium for end-to-end tests against `rfb serve` and the sim plugin.

## Build

- `webui/package.json` and `webui/package-lock.json` are committed; dependencies are installed with `npm ci`.
- `option(RFBENCH_WEBUI "Build the web UI with Node.js" ON)`; the asan and tsan presets set it `OFF`, and then only the
  placeholder is copied and no `webui` tests are added.
- `webui/CMakeLists.txt`: when `RFBENCH_WEBUI` is on and `find_program(npm)` succeeds and `node --version` is ≥ 22, a custom target `rfbench_webui`
  (part of `ALL`) runs `npm ci` (only when `package-lock.json` is newer than `node_modules/.package-lock.json`) and
  `npm run build` with output in `${CMAKE_BINARY_DIR}/$<CONFIG>/webui`. Without Node it copies `webui/placeholder/index.html`
  there instead (a page saying the UI was built without Node.js) and prints a CMake warning.
- Vitest runs as CTest test `rfbench_webui_unit` (label `webui`). Playwright runs as `rfbench_webui_e2e` (label `webui_e2e`)
  only when `npx playwright --version` succeeds; browsers are installed once by hand with `npx playwright install chromium`.
  CTest passes the path of `rfb` in `RFBENCH_RFB` (`$<TARGET_FILE:rfb>`) and the built web UI directory in
  `RFBENCH_WEBUI_DIR`; Playwright's `webServer`
  starts `$RFBENCH_RFB serve --port 18080 --webui $RFBENCH_WEBUI_DIR`, which loads the sim plugin from `rfb`'s `plugins/`.

## Screens

- The page has no title bar and no header controls: the colour scheme switch (auto, light, dark) sits in the General
  card of the device rail (Workspace below). Auto follows the system's `prefers-color-scheme` and is the default;
  a choice the user made is kept in `localStorage` (doc/plan.md#p5l).
  The `?scheme=` URL parameter overrides the choice for one page load and is not stored.
- **Devices**: the result of discovery and the open devices; open and close a device; shows who controls each.
  - Discovery runs on its own while this screen is shown and stops when it is left: one `devices.discover` at a time, the
    next one `discover_interval_ms` (2 s, `webui/src/lib/discovery.ts`) after the previous one ended. The measured time of
    one `devices.discover` on the bench (2026-12-11, `rfb devices --log-level debug`, one plugin per run and every plugin
    in one run): sim 1 ms, tinySA 2 ms (its sysfs scan), FSH 80 ms at a configured address (`*IDN?` over the LAN),
    soapy 21 ms (SoapySDR enumerates its drivers), and 80 ms with all of them in one run — the round waits for the
    slowest driver under the server's shared 5 s deadline. The interval is 25 times the slowest driver, so a page never
    asks for a discovery the server is still answering.
  - The discovered and the open devices come in the server's order, sorted by plugin name, then label, then address
    (doc/protocol.md); the page never reorders them, and rows are keyed by address.
  - A small line under the heading shows the time of the last finished discovery, a "Discovering…" mark while one runs
    and the interval ("every 2 s"); there is no Discover button.
  - Every row names its device by the display name of doc/plan.md#p5n (`label` plus the last six characters of the
    `serial`, `R&S FSH20 · 55/030`); the address stands under it as a detail. An open device row has a Close button that
    sends `device.close`; its answer and the `device.closed` event both take the row out of the list.
- **Device**: the workspace of doc/plan.md#p5l: the tile grid fills the page and the device rail stands hidden beside
  it — one ☰ at the top left brings it as an overlay over the plots (Workspace below); the tiles are views only and
  carry no device chrome.
  - The card of a device, from top to bottom: its display name — the `label` and short `serial` of its `devices.list`
    entry, the schema's `device_label` until that entry arrives, the session id as a tooltip — under its colour dot
    and colour edge, "Refresh" and its control button ("Take control", or an "In control" mark and "Release control");
    the state chips — the correction or calibration state (`vna.calibration`, or the transducer states), the run
    state (continuous or armed, streaming for a device with only iq streams) and the position chip when the schema
    carries a parameter tagged `device.position` (the label of the `position.fix` value with the satellite count —
    `Low · 8`; no chip while no fix is valid) — and Run/Stop and Single; then the schema's chips as keys that open
    their fields inside the card, one chip at a time, the card scrolling when they need more room than the rail has.
    There is no Details key and no values list: every parameter of the schema sits in a chip;
  - Run/Stop writes the parameter tagged `spectrum.continuous` (the button reads Stop while it is true, Run while it is
    false) and Single runs the action tagged `spectrum.single_sweep`; each exists only for a schema that has the
    parameter (writable boolean) or the action, and is disabled without control, its tooltip saying to take control.
    Alt+R toggles Run/Stop and Alt+S starts a single sweep for the focused tile's device when this client controls it.
    A stopped device sends no frames, so every tile of it — trace and waterfall — keeps the last frame, not greyed;
  - the status strip of the card: the busy countdown, every running operation with its progress and, when it is
    cancellable, its Cancel button, and the outcome of the last one; it stays visible whichever group is open or
    closed; the provenance of the shown frame stands under every plot;
  - the card is built from the schema (`lib/groups.ts`): the keys are the common chips of the owner's review —
    Frequency, Bandwidth, Amplitude, Sweep, Trigger, Position, Setup, Traces, Markers, Measure, Generator — in that
    order, and a chip appears only for a schema that fills it. A parameter's place is decided by its schema group when
    the group's id names a chip (the plugin declares the groups; the FSH's `frequency`, `amplitude`, `setup`, `position`
    and `markers` and the tinySA's `sweep`, `amplitude` and `setup` among them), else by its tag (`spectrum.center` and friends in Frequency,
    `spectrum.rbw`/`vbw`/`vna.if_bandwidth` in Bandwidth, `spectrum.ref_level`/`attenuation`/`preamp`/
    `level_unit`/`display_range` and `correction.transducer` in Amplitude, `spectrum.sweep_time`/`continuous`/
    `single_sweep` in Sweep, `spectrum.trigger` in Trigger, `device.position` in Position, `device.mode` in Setup,
    `spectrum.detector`/`trace_mode`/`average_count`/`average_domain`/`trace_enabled` in Traces, `generator.*` in
    Generator); an `auto_of` switch belongs to its target's chip, and everything a tag and a group do not name goes
    into Setup — the More group is dissolved. A chip toggles its fields inside the card and closes the open chip;
    Escape closes the open chip first and only then hides the rail. For a schema with a trace stream the card adds the
    layer-2 Traces and Measure chips of Layer 2 below into that order; only one chip of a card is open at a time.
    The Traces and Measure chips render their controls (`TracesControls`, `MeasureControls`); the Markers chip shows
    the parameters and actions a plugin groups as `markers` — the FSH's marker actions today — as buttons.
    The Transducers parameters (`correction.transducer`) sit in the Amplitude chip under their own sub-heading, so an
    SDR — which carries no `correction.transducer` — shows no sub-heading.
  - Every field sits in the chip grid `label | value box | unit column` (`src/Parameter.svelte`): the boxes of one chip
    share one left edge and width, the unit column has a fixed width, so a `%`, a `dBm` or a changed SI unit never
    shifts a box; a choice box spans the box and the unit columns and sizes to its longest label, never truncated.
    Control per parameter type: `boolean` switch; `integer`/`real` number field with unit and, when `ranges` has one entry, a slider
    (logarithmic when `log_scale`; a continuous `log_scale` range steps through 1-3-10 with its ends, as an
    analyzer's knob does); two or more `allowed` values are the slider's only positions, a single one a select; an
    `integer` slider sends whole numbers; the field still takes any value, which the device may coerce — and a value
    committed into an `allowed` list snaps to its nearest entry first (a tie to the smaller one), the device's own rule
    staying; `choice` select; `text` field; `table`, arrays and bytes
    read-only views (editors come after M1). An SI field — a `Hz` or `s` parameter — is a plain text box: no slider,
    no allowed-list select, SI-prefixed text only. A parameter with `auto_of` draws its label on its own line with an
    indented "auto" caption above the switch, and its value box on the switch's line; the box is read-only — focusable
    and copyable, not disabled — while auto is on and then shows the device's value. `read` access: read-only display.
  - Number fields take an SI prefix, a decimal comma or point, and an optional unit equal to the parameter's unit,
    case-insensitive: `100M`, `450MHz`, `450 M`, `100 MHz`, `100mhz`, `2.4G`, `1,1g`, `868,5M`, `1.5k`, `433.92 M`,
    `1e6` and `-30` all parse. The prefixes are
    case-insensitive where that is unambiguous: `k`/`K` kilo, `g`/`G` giga, `t`/`T` tera; `M` is mega, and `m` is mega in
    a field whose unit is `Hz` but milli in any other unit; `u`/`µ` micro, `n`, `p`. So `1g`, `1G`, `1 GHz` and `1ghz`
    all give 1e9 in a `Hz` field. A unit with `dB` in it (`dB`, `dBm`) takes no prefix. Text that is no quantity of the
    field shows a message beside it — `not a number` or `unknown unit `x`` — keeps the typed text and sends nothing,
    so the field keeps the value it had.
    An `Hz` or `s` field shows its value in the unit with the shortest exact representation — a mantissa of at least 1
    preferred, the larger unit on a tie, the mantissa at the field's 6 significant digits — with the decimal comma and
    the readouts' minus sign (U+2212): `868` Hz,
    `8,68` kHz, `450` MHz, `1101` MHz, `1,1` GHz, `868,5` MHz, `120` ms.
    Every other numeric field keeps the prefix rule — the prefix that holds the mantissa in 1..999, at most 6
    significant digits and trailing zeros dropped — and shows the same split: the mantissa in the box, the scaled unit
    in the unit column (`300` mV, `2,4` GHz). A value of an empty unit stays plain when it is an integer (`450`);
    a non-integer of an empty unit takes the prefix rule with no unit appended; 0 shows plain whatever the unit.
    Integer parameters still reject fractions after the prefix is applied. A read-only display — the read-only value
    fields — shows at most 4 significant digits (`9,863` kHz, `100` MHz, `2.5` MS/s).
  - A value is sent on Enter or when the control loses focus; the control shows the read-back value — the `device.values`
    event that precedes the response (doc/protocol.md) — and beside it the outcome of the write: a `coerced` outcome
    shows the value the device applied (`coerced to 12.35 kHz`, the read-only form), a `rejected` outcome
    shows the plugin's message.
  - Actions are buttons inside their chip; `prompt` is shown in a confirmation dialog first; a long action shows its
    progress and a Cancel button in the status strip when `cancellable`.
  - A busy device shows "busy until hh:mm:ss" and a countdown in the status strip; while it waits for an external event
    (`device.busy` with `until` null, the device model §4.5 trigger wait) it shows the event's note — `waiting for
    trigger`; writes made meanwhile are shown as pending beside their field.
  - Without the control token the panel is read-only and offers "Take control".
  - "Refresh" reads all values (`device.read` with empty `ids` and `refresh: true`) and shows them.
- **Plots**: one trace tile per `trace` stream, one line per channel (S-parameter streams have the views of
  [VNA views](#vna-views), other complex channels show as magnitude in dB; `iq` streams and 2-D frames are not
  plotted): x axis with its unit (Hz scaled to kHz/MHz/GHz), y axis with the channel unit, the readout corner of
  Layer 2 in the plot's top-right corner, the provenance line of Layer 2 under the plot and — when the plot's
  "Provenance" toggle is pressed — the full provenance of the shown frame (RBW, detector, trace mode, …). Frames whose settings sequence is older than
  the last write are drawn greyed until a valid one arrives. A plot redraws at most once per animation frame with the newest
  frame only: frames that arrive between two redraws are dropped, so a stream faster than the display costs the main thread
  no more than the display's rate.
- **Waterfall**: a view (below) that draws a spectrogram of a trace stream from the frames of its own subscription
  (`webui/src/WaterfallView.svelte`, `lib/waterfall.ts`). Its canvas has one canvas pixel per device pixel across and as many
  rows as the tile's `rows` setting; the newest frame is the top row and the history moves down by copying the canvas onto
  itself. A row is the first channel resampled to the width (the maximum of the bins in a pixel), coloured by the palette
  between two levels, with a colour bar and the x window's two ends under it. A change of the x window (unit, first or last
  value, point count) or of the canvas size clears it. It greys while the shown frame is stale. The canvas keeps the trace
  view's left margin and right margin (50 + 30 px axis and label, 12 px), so a waterfall tile above or below a trace tile of
  equal width lines up with its plot area. The Display button of the tile opens a popup with the tile's settings: follow the
  level axis (default) or a floor and ceiling in the stream's unit, the palette (turbo, gray, heat) and the row count
  (20 to 2000, default 300). Following takes the device's level axis, or the stable fallback axis of the Level axis item
  below when the device has no level tags.
- **Level axis**: the plot's y range is `ref_level − display_range … ref_level`, from the device values whose parameters
  carry the tags `spectrum.ref_level` and `spectrum.display_range`, and it updates when those values change. An "Autoscale"
  checkbox per plot (off by default) lets uPlot scale to the data instead. A device that does not carry both tags keeps a
  stable level axis (P5s1): the range of the first frame, rounded out to whole 10 dB steps, kept until Autoscale is switched
  on or the frame's x window changes — generic, no device-specific code.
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

## Layer 2

Layer 2 runs in the server (doc/measurement.md, doc/protocol.md#layer-2); the web UI sets it and shows its results.
Nothing is device-specific: it works on every trace stream.

- **Settings** (`lib/measure.svelte.ts`): per device session and trace stream, the layer-2 traces (number, source,
  mode, average count — `traces`), the peak excursion, the
  markers (each with its trace number) and the trace math (`memory_math`: none or a memory slot MEM1–MEM4), held in the
  browser and sent whole with `measure.set` on every change. Which traces and which memory slots are drawn is
  browser-side per session (the Traces tab's Show checkboxes); the slots' files arrive with the answer of their store or
  load. A new session (the device watched again) starts with none.
- **Measure chip** of the card (`src/MeasureControls.svelte`): a stream select when the device has more than one trace
  stream; the trace mode, the average count and Reset are in the Traces tab below; a **Marker →**
  menu that acts on the active marker — **Center** and **Reference level** write its x and y to the device (ordinary
  parameter writes of the parameters tagged `spectrum.center` and `spectrum.ref_level`; they show when the schema
  carries a writable tag — a device without the tag or with a read-only reference level shows no action — and are
  disabled without control, their tooltip saying to take control, as Run/Stop is). Center writes the marker's x, so it
  shows only when the shown frame's x axis is in Hz: in a zero span the x is seconds and the centre a frequency, not the
  marker's x. Reference level writes the marker's level, so it shows only for a marker on a real channel (a complex
  channel's `y` is re/im, not a level). The relative items — **Next peak**, **Peak left**, **Peak right**, Delta, N dB down and Noise — and Center,
  Reference level and the keyboard moves need an active marker and are disabled when the stream has none, and **Peak**, **Next
  peak**, **Peak left**, **Peak right** and **Min** place a marker of that kind relative to the active marker (Peak and
  Min absolute); then Delta (a next peak that is a delta to its marker), N dB down (with its dB value, default 3) and
  Noise add a marker: Noise adds a `noise` marker (doc/measurement.md#noise-marker) at the window's centre — the
  parameter tagged `spectrum.center`, else the midpoint of `spectrum.start` and `spectrum.stop` — fixed there for the
  user to drag onto the noise; Excursion sets the
  peak excursion of next peak, peak left and peak right (dB, default 6); a frequency field adds an `x` marker. Every
  added marker carries its trace: the relative additions — next peak, peak left, peak right, Delta, N dB down — inherit
  the active marker's trace number and channel, so their `of` and `reference` resolve on the same channel, and Peak, Min,
  Noise and the frequency field's marker sit on trace 1. The
  active marker is the one whose name was clicked, or the newest one: adding a marker makes it active. Each marker row
  has the marker's name (click: active), its rule (`, fixed` when it does not track), a track checkbox for the searching
  kinds (peak, min, next peak, peak left, peak right), a Δ select (the marker it is a delta to, or none), a trace select
  (the layer-2 trace it sits on, `T1`–`T6`, or a memory slot MEM1–MEM4: `trace_no` or `trace` of
  doc/protocol.md#layer-2) and a Delete
  button. Markers are named `M1`, `M2`, … in the order they were added; a delete keeps the others' names, drops the
  markers placed relative to it and clears the deltas to it. Layer 2 needs no control: a watcher sets its own, except the
  Marker → Center and Reference level writes, which need it.
- **Traces chip** of the card, next to Measure (`src/TracesControls.svelte`), for a schema with a trace stream: the
  same stream select — the Measure chip's chosen stream, shared per session — then the **Traces tab**. Trace rows, one per trace 1–6 (doc/measurement.md#traces): its number in
  its colour (the n-th of six `--uplot-trace-n` colours), a source select (the stream's channels), the source channel's
  device detector as a device control — the parameter tagged `spectrum.detector` whose id is `detector` for `trace[1]`
  and `trace[n].detector` for `trace[n]` (device model §5 Device traces), read-only without control — the mode select
  (Clear/write, Average, Max hold, Min hold, View, Blank), the average count (for Average) and a Show checkbox (which
  traces the tile draws, browser-side per session; every non-blank trace is shown by default); a source channel the
  schema carries no detector parameter for (the sim's `trace[2]`; an S-parameter channel shows none either) shows no
  detector control.
  A Reset button (`measure.reset`) restarting every trace. The tab applies to every trace stream, S-parameter streams
  included: their channels pass through trace processing unchanged (doc/measurement.md#trace-processing) and the tab
  sources them like any channel. Then the
  device's own rows, as device controls (writes, needing control) labelled as the device's: the trace enable switch of
  each device channel but `trace[1]`, which is always delivered (`spectrum.trace_enabled`), its detector
  (`spectrum.detector` per channel), the device trace mode
  and the device sweep count (`spectrum.trace_mode`, `spectrum.average_count`) — the device's hold or average stays a
  device parameter (doc/measurement.md#traces). Then the memory rows: one row per slot MEM1–MEM4 — the name, a Store
  button (`measure.store`), a Clear button (`measure.clear`), a Show checkbox (drawn beside the live trace), Save
  (downloads the slot's file, `measure.save`) and Load (uploads a file, `measure.load`) — a "Store from" trace select
  (`T1`–`T6`, default `T1`: the `trace` of the store) and a Math select (none, MEM1,
  MEM2, MEM3, MEM4: `memory_math`). A refusal (a store with no frame yet or from a blank trace, a load whose file does
  not fit the stream) shows as the tab's error; a math that did not apply to the shown frame shows its reason under the
  Math select. The
  slot's file arrives with the answer of its store or load and is kept per session and stream — a page reload keeps no
  files, the user loads them again. The tab carries no trigger control: the trigger is per acquisition, not per trace
  (device model §5 Trigger). The `spectrum.trace_enabled` tag maps to the Traces chip, so its parameters stay device
  controls of that tab.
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
  it (its x follows the pointer, still fixed). The click and drag work on every trace view, the VNA views included: a
  trace view's click keeps the marker's channel and trace number, and a new marker sits on the stream's default trace —
  in the split layout, on the plot's own trace — while a click on a VNA tile places on the tile's channel — the stream's first when the tile shows none — and sets a
  new marker's channel to it; a VNA tile draws the markers of its channel while the readout corner lists all of the
  stream's.
- **Keyboard** on a focused plot (`lib/keys.ts`, listed in the plot's tooltip): `←`/`→` move the active marker by one
  point and `Shift+←`/`Shift+→` by a tenth of the window, fixing it at the new x like a click; `↑`/`↓` add a marker at
  the next peak to the right / left of the active marker (Peak right / Peak left), which becomes active; `p` adds a peak
  marker, `n` adds a new `x` marker at the window's centre, `Delete` removes the active
  marker, `c` writes it to the centre, as Marker → Center (shown when the schema has a writable `spectrum.center` and the
  x axis is in Hz, disabled without control). A move, a peak placement or a delete sends the new settings with `measure.set`; layer 2 needs no control, so
  any client moves its own markers, and only the Marker → Center and Reference level writes need control. The items that
  need an active marker — the Marker → writes, `c`, `↑`/`↓`, a move, a delete — are disabled when the stream has none.
- **Trace view**: every marker found is drawn on the plot as a triangle at its x and level with its name, an N dB down
  marker as a bar between its two crossings, a noise marker at its level with its density; complex channels are drawn at
  their magnitude in dB. On a processed frame (a `measure` header with `traces`), the overlay draws one series per
  shown trace's delivered channel in its trace's colour (the colour slot is the trace number, doc/measurement.md#traces)
  and the raw channels it appends cycle the same six `--uplot-trace-n` colours, starting at the colour after the
  highest-numbered shown trace's and wrapping within the six, colour 1 when no trace is shown; the split layout draws one plot
  per shown trace. A trace's delivered channel is the frame's channel of the non-blank trace with that number, in the
  order of the header's `traces` entries — a shared source delivers two channels of the same id, so the position, not
  the id, ties a trace to its channel.
  A shown memory is drawn beside the live trace as a dashed line in its own colour with its name
  (MEM1–MEM4) when its x axis equals the shown frame's — the same check as the trace math's axis rule — and is not drawn
  otherwise; the plot container carries `data-memory` listing the shown slots and `data-series` counting the series it
  draws; under an applied math (`memory_math` with an empty reason) no memory is drawn and the plot's level axis
  scales to the result (a difference around 0 dB, not a level) instead of the device's fixed axis. A marker on a memory
  is drawn on that memory's line when the memory is drawn; the readout corner lists every marker either way. The
  readout corner (`src/ReadoutCorner.svelte`, in the plot's top-right corner on the trace view and on every VNA view)
  lists each marker of the stream, one aligned line each in a grid of columns — the name (bold on the active marker),
  its x in the frame's unit with the SI rule of the fields (`870,2` MHz), its level with one decimal (a complex value
  as magnitude in dB, the unit column then reading `dB ∠ 90,0°`), and then, per marker: the Δ of a delta marker
  (`Δ −2,5 MHz / −72,0 dB`), the two crossings and the bandwidth of an N dB down marker (`99,985 MHz – 100,015 MHz,
  BW 30 kHz`), the density of a noise marker (`−163,7 dBm/Hz`), and `⚠` with the warnings of a found marker; a marker
  the frame did not find reads `not found — <warnings>`, and a stream without markers reads `no marker`. The corner is
  pointer-transparent, so markers stay draggable under it; the marker table under the plot is gone.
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
that device, or adds a tab for it. The id is the session id of the current server run; when the server has no open device
with it, the page says "Device <id> is not open" with an "All devices" button.

- **Device keys** (`lib/devices.ts`): a layout names a device by its address, which outlives a server run, and the
  workspace looks the session id up in `devices.list` (read at load and after every `device.closed`). A tile whose
  address is not open shows "Device <address> is not open" and an Open button (`device.open`, no error banner); the tile
  keeps its place and turns into the device's tile when it opens or reopens, under whatever id it got. The layout
  actions stay on the previous open device until that device closes.

- **Session store** (`lib/session.svelte.ts`): one `DeviceSession` per open device (created in an `$effect.root`, so no
  effect's teardown freezes its derived state) holds its schema, values, control,
  busy state, operations and frames; every tile and the device's card share it through a `SessionPool`, so
  the device is watched once (`device.watch` on the first panel, `device.unwatch` one tick after the last one lets go).
- **Views** (`lib/views.ts`, components bound in `src/view_components.ts`): a view has an id, a label and
  `accepts(schema, stream)`, decided from the stream's kind and channels, never from a device name. `trace` (label Trace,
  uPlot, `TraceView.svelte`) and `waterfall` accept a stream of kind `trace` that has channels and is no S-parameter
  stream ([VNA views](#vna-views)). A device's offers are its
  streams through each view in turn; a tile's view select lists them. The device kind is a capability signature:
  the stream kinds and the tag namespaces of the schema (`trace:correction+spectrum`).
- **Layout model** (`lib/layout.ts`): a tab is a split tree of tiles; a tile is `{device, stream, view, settings}`, a split is
  `{dir: row | col, kids, sizes}` (sizes are weights). The workspace is `{version, tabs, active, defaults}` with a saved
  default tree per kind, kept as JSON under the `localStorage` key `rfb:workspace` and exported and imported as a file
  (`rfbench-layout.json`). Version is 2 (a tile's `device` is an address); a version 1 file is migrated by dropping its tabs, whose session
  ids mean nothing in another run, and keeping its saved defaults; a file with a newer or missing version, or that is not
  JSON, is refused, and a tab whose tree is invalid is dropped.
- **Rail** (`webui/src/Rail.svelte`, `lib/rail.ts`): hidden by default; the one ☰ button — always visible at the top
  left of the plot area — brings the rail as an overlay over the plots, and a press outside it or Escape hides it again.
  The rail keeps no state: a reload leaves it hidden. It holds the General card first — the colour scheme segment
  (Auto, Light, Dark), the layout presets and the layout actions ("Save as default for this kind", "Reset", "Export",
  "Import", the notice of one) — then one card per device the active
  tab shows, in the server's list order, and a card with only its name and an Open button for an address the tab names
  that is not open; a device no tile names has no card. Nothing is device-specific: the chips and the buttons
  come from the schema and its tags. The card column scrolls on its own
  when the cards need more room than the screen has, so the page itself never scrolls.
- **Tiles**: every tile is a view only. It has a header: the device list — a button showing the readable display name
  (ellipsized when long, the full name on hover) with a ▾ arrow; pressing it opens a popup that lists the open devices
  by their display names and points the tile at the chosen one, and a press outside it or Escape closes the popup again,
  Escape returning the focus to the button — then the view select, split side by side, split stacked,
  maximize or restore (also Alt+M) and close; the last tile of a tab cannot be closed. A press, focus inside or
  Alt+1 … 9 focuses a tile; the focused tile (blue border) is the device the layout actions and Alt+R/Alt+S act on, and
  its card rings — the ring, with a scroll into view, is the only mark of the active device. Pointing a tile at another
  device keeps its view when that device offers it. A maximized tile is the only one mounted, so the others do not draw.
- **Control per device**: control belongs to the device's session, so every tile of a device shares it. Each card
  carries its own control button, Run/Stop and Single and acts on its own device whatever the focus is; a write from a
  card goes to that card's device. Tiles of a device this client controls show an "in control" badge and the card an
  "In control" mark; no other chrome names the active device.
- **Dividers**: between two neighbours a `separator` is dragged with the pointer or, focused, moved with the arrow keys
  along the split (2 % of the split a step, 10 % with Shift). A move never takes a tile below 220 × 150 px. When the tiles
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
  `vna_phase` Phase (degrees, wrapped to ±180°, or unwrapped with the Unwrap checkbox), `vna_polar` Polar (|S| and
  angle), `vna_delay` Group delay (−dφ/dω from the unwrapped phase over ±2 points, in ns; the axis spans the points
  within 30 dB of the channel's peak, so the noise outside a filter's pass band does not swamp it). So the 2×2 preset
  of a network analyzer is S11 log mag, S11 Smith, S21 mag + phase, S11 VSWR, and a kind with an S-parameter stream and
  no saved default starts from it (`startPreset` in `lib/views.ts`).
- Each tile has a Channel select, kept in the tile's settings (`channel`, and `unwrap`): one channel, or All on log mag,
  phase, VSWR and group delay. Without a setting a tile shows the first reflection (S11), and Mag + phase and Group
  delay the first transmission (S21). A tile draws the first delivered channel of its id, also when a processed frame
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
  markers of the stream (doc/plan.md#p6, doc/measurement.md#markers) are drawn on the cartesian views at their magnitude
  in dB and on the Smith and polar views as a dot at their point, can be placed and dragged as on the trace view, and
  the readout corner lists them beside the cursor readout — a marker on S11 reads its complex
  value as magnitude in dB and phase in degrees. A marker on a memory is drawn on that memory's line when the memory is
  drawn; the readout corner lists every marker either way. A shown memory is drawn beside the
  live trace in every view — a dashed line on the cartesian views at the tile's channel's format, a second trace on the
  Smith and polar views, in its own colour with its name — when its x axis equals the shown frame's, and is not drawn
  otherwise or under an applied math; the cartesian views draw the result (data / memory) like any complex channel.
- The card's Bandwidth chip holds `vna.if_bandwidth` with the analyzers' RBW.
- Calibration: the card's state chip shows `vna.calibration` (`no correction` for `None`, else `cal <type>`), and the
  header of every tile whose last frame has `uncalibrated` set shows an `uncalibrated` chip.
- Tests: `lib/vna.test.ts` (the stream test from the tag, the default channels, dB and phase, unwrap across ±180°
  either way, the group delay of a linear phase, VSWR, Γ to Z and back, every point of constant R or X on its circle,
  the nearest point, the axis ranges); `e2e/vna.spec.ts` on its own server (port 18400) with `sim:vna`: the 2×2 preset
  a fresh VNA opening in the 2×2 preset with every view drawing (non-blank canvas), a channel and a view per tile with Unwrap, a window write reaching every
  tile, the card chip and the tile chips of an uncalibrated and a calibrated device, the Smith readout, and the
  screenshots `test-results/vna-1920x1080.png` and `vna-1366x768.png`.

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
  `layout.test.ts` the split tree (split, close, resize clamping, minimum sizes, presets, retargeting, tab titles) and the
  versioned JSON (round trip, refusal of a wrong or newer version, invalid tabs dropped), `views.test.ts` the registry's
  `accepts`, the offers and the kind signature, `workspace_store.test.ts` the localStorage entries, `rail.test.ts` the rail's cards (one per device of the tab, the open ones in the server's order, the
  not-open addresses after them), the state chips and the position chip of the `device.position` tag (the label of
  the fix value with the satellite count, the label alone while no fix is valid, nothing for a schema without the
  tag), `session.test.ts` the
  pool (one watch for several panels, unwatch after the last and none for a closed device, frames per stream,
  control, the Run/Stop parameter and Single action from the tags, the busy text: the countdown while `until` has an
  end, the event's note — `waiting for trigger` — while `until` is null and the note is not empty, and plain `busy`
  when a null `until` carries no note), `devices.test.ts` the address-to-id lookup and the
  order of the list, and
  `measure.test.ts` layer 2 (the marker names, next peak and N dB down from the newest marker, the new kinds min, peak
  left, peak right and noise added relative to the active marker, the Marker → Center and Reference level writes only
  with the tag and control, the click and drag placement of a fixed `x` marker, the keyboard moves, the layer-2 label —
  one numbered segment per processing trace —, the provenance line with calibration and transducer, the readout corner
  lines — the SI x and level with the comma and the minus, the complex value as `dB ∠ phase°`, the Δ of a delta, the
  crossings and BW of N dB down, the noise density, the warnings and not found —, the trace settings — the six default
  traces, a trace's mode, source and count edits, the
  shown traces toggled per session, the marker's trace number and trace select —, the
  memory settings — the shown slots toggled per session, the file of a stored slot kept per
  session and stream, the marker's trace select, the provenance line's memory part
  — and the settings sent whole per stream), `keys.test.ts` the keyboard map (the moves by one point and a tenth of the
  window with Shift, peak right and left with up and down, `p` and `n`, `Delete` and `c`, nothing without an active
  marker, and the help line), `plot.test.ts` the level-axis helpers (the two tags → the range, or null when a tag is missing; the stable fallback axis
  rounds a frame's range out to whole 10 dB steps and is null for an empty frame), `waterfall.test.ts` the waterfall helpers (the colour index with clamping below and above the axis, the max resampling,
  the window key, the tile settings with their defaults and limits, the palettes), `groups.test.ts` the
  chip mapping (the schema group id wins over the tag, an `auto_of` switch follows its target, the residual goes to
  Setup, a chip the schema leaves empty is left out, the chip order) and, walking every plugin's schema fixture in
  `lib/fixtures/`, that every parameter and action lands in exactly one chip; `name.test.ts` the display name (label with the
  short serial, a label alone, a serial alone, the fallback), `discovery.test.ts` the discovery schedule on fake
  timers (one call at a time, the next one an interval after the previous ended, a failed call keeps the schedule, and
  nothing runs once the list page is left), `panel.test.ts` the schema-to-panel-model mapping (one section per group in
  schema order, groups nested by parent, a control per type, choices as select options, auto
  switches, sliders (allowed and 1-3-10 stops, whole numbers for an integer), an action's prompt and flags, text
  conversion with the snapping of a value into its `allowed` list) and `protocol.test.ts` the protocol client (hello
  first, answers matched with their request, an error answer rejects the request's promise, events reach the subscribers
  of their name even when one handler throws, binary frames, the perf counters behind the flag).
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
  reload keeps them, and the screenshots `test-results/waterfall-light.png` and `-dark.png` are made;
  `multi.spec.ts` — on its own server with three sims (`sim:analyzer`, `?seed=2`, `?seed=3`): every preset on each device;
  two devices in one tab show two cards and one the tab does not show none, a write and control per card and a write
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
  grid scrolls; screenshots `test-results/workspace-1920x1080.png` and `-1366x768.png`; `responsiveness.spec.ts` runs the sim at its
  fastest stream (~100 frames/s) and asserts a Center write shows within 200 ms and that the plot redraws at most once per
  animation frame with the newest frame only; `softkeys.spec.ts` checks the rail and the chips: the rail is hidden by
  default and the ☰ brings it as an overlay over the plots, an outside click or Escape hides it again, a chip opens its
  fields and another chip replaces them with its own, the same chip and Escape close them (Escape closing the chip
  first and leaving the rail standing), the Details chip is gone, the page has no vertical scroll at 1280×800,
  the card's status strip shows a running operation with every chip closed, and a chip with more fields than fit
  scrolls in the rail instead of on the page; `measure.spec.ts`, on its own server (port 18550) — an average of 20 narrows the noise spread to under half, a max
  hold is at or above every plain frame of its window, the card's Peak finds the tone at 100 MHz and −40 dBm, Next peak a
  noise peak, a delta, N dB down its bandwidth, a window change restarts the hold, the 2×2 preset shows the readout
  corner in both trace tiles, and the screenshots `test-results/measure-average.png` and `-max-hold.png` are made;
  `markers.spec.ts`, on its own server (port 18650, `sim:analyzer` and `sim:vna`) — a click places the active marker and
  a drag moves it (fixed, out of window in a narrower window), the Marker → Center write moves the sim's centre, the
  keyboard moves the marker one point and `p` places it at the peak, the readout corner lists every marker one aligned
  line each, the noise marker (detector `sample`) reads about
  −164 dBm/Hz, and a marker on the sim VNA's S11 reads its complex value;
  `traces.spec.ts`, on its own server (port 18850, `sim:analyzer`) — the Traces chip opens the tab with the six trace
  rows; the device rows write `trace[2].enabled` and trace 2 on `trace[2]` with Max hold: the overlay shows the held
  line beside the plain one and the split layout one plot per shown trace, stacked with the same x window; a marker set
  to T2 reads the held trace and keeps its trace; a memory stored from T2 keeps its mode; and the screenshot
  `test-results/traces-split.png` is made;
  `memory.spec.ts`, on its own server (port 18750, `sim:analyzer` and `sim:vna`) — the memory rows of the Traces tab:
  a stored memory is drawn beside the
  live trace (the provenance line names it and the plot container carries `data-memory` with the shown slots), data − memory reads ≈ 0 dB on an unchanged
  signal (a marker on the result), a VNA S21 data / memory reads ≈ 0 dB / 0° (a marker on S21), a memory saved and
  loaded back still reads ≈ 0 dB / 0°, a load of a file that is not a frame shows the refusal, and a math whose memory
  does not match the frame shows its reason under the Math select;
  `control.spec.ts` — two tiles of one device: take control from the card, write RBW there, both tiles follow; a mixed
  tab: the ring follows the focused tile and control stays on its card; `zero_span.spec.ts`, on its own server (port
  18450) — the sim analyzer in zero span shows a time axis from 0 to the sweep time and a marker reads seconds;
  `scheme.spec.ts` switches the colour scheme (auto, light, dark) in the General card of the rail and checks the choice
  survives a reload; `sim.spec.ts` checks the list: the sim row appears without a click, its row shows the display name,
  the card's heading is the display name with the session id as a tooltip, and Close on an open device takes its row out.
- `webui/e2e/manual/p5l.ts` makes the design screenshots (`build/p5l/final-…png`) of doc/plan.md#p5l by hand; it is not
  part of CTest.
- The protocol client and the plots keep debug marks behind `window.__rfb_perf` (off by default: no flag, no measurement);
  they time the decode and the plot per frame and count the redraws, which the responsiveness test reads to assert the
  redraw rate.
