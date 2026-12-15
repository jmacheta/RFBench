# The layout of the device controls in the left panel (research)

Research for the owner's note of 2026-12-15: the device card in the device rail is hard to navigate — many keys,
rows that wrap, a Traces tab that is hard to read, markers that are not intuitive. This document is research and a
proposal only; it changes no code and no document. Sources for instrument facts are the manuals and pages listed at
the end ([Sources](#sources)); nothing here is taken from memory. The screenshots were taken on 2026-12-15 from
`rfb serve` with the sim plugin (`sim:analyzer`), headless Chromium at 1280×800, and are saved under
[img/](img/); the scripts that made them are scratch files under `build/` and are not part of the repository.

The owner's five points are binding inputs and are answered in [Recommendation](#recommendation):

1. one key of a card open at a time — kept by every option below;
2. each trace and each memory slot a collapsible section with a master on/off switch, an inactive one showing no
   parameters;
3. the memory's plot label must not collide with the marker names M1, M2, …;
4. what a second peak marker does, and how markers are added, moved, switched and deleted;
5. a left-panel structure that fits a narrow rail and scales from the tinySA to the FSH and RSA.

## The problems seen now

The rail is 17 rem wide (`webui/src/Rail.svelte:106`, `.rail { width: 17rem; }`) and the card inside it scrolls with
the whole column (`Rail.svelte:130-136`). Everything below is what the sim shows at that width; the FSH and RSA have
more keys than the sim, so their cards are worse.

### 1. The key bar wraps to three rows

[img/02-card-closed.png](img/02-card-closed.png): the sim's card already shows eight key buttons — FREQUENCY,
BANDWIDTH, AMPLITUDE, SWEEP, MORE, MEASURE, TRACES, DETAILS — laid over three rows below the chip row (`continuous`,
Stop, Single). The keys are one
`flex-wrap` toolbar (`webui/src/DeviceCard.svelte:238-248`, `.keys { flex-wrap: wrap; }`) built from the schema's tag
groups plus the three fixed keys (MEASURE, TRACES, DETAILS) at `DeviceCard.svelte:124-136`. The group list is fixed in
`webui/src/lib/groups.ts:17-62`: Frequency, Bandwidth, Amplitude, Sweep, Trigger, Transducers, Position — and the More
catch-all at `:64-65`, appended to the menu at `:77`. The FSH
schema fills Trigger, Transducers and Position
(`plugins/fsh/src/schema.cpp`: `spectrum.trigger`, `correction.transducer[n].*`, `device.position`), so an FSH card
carries eleven keys and wraps to three or four rows; the tinySA fills Frequency, Bandwidth, Amplitude, Sweep, Trigger
and More (`plugins/tinysa/src/schema.cpp`: no `correction.*`, no `device.position`), nine keys, still three rows.
The wrapping is not a bug of one device: the bar's row count grows with the schema and the panel cannot widen.

### 2. An open group is a flat list of tall rows

[img/03-card-frequency.png](img/03-card-frequency.png): the Frequency group stacks five parameters, each a label row,
a number field and a slider — ten rem of card for five values. `Panel.svelte:74-101` renders one `Parameter` per id in
schema order; a parameter with a `ranges` slider draws field plus slider (`doc/webui.md` "Control per parameter
type"). A group with many parameters (the FSH's Amplitude: unit, reference level, display range, attenuation, preamp;
its Bandwidth: RBW, VBW, detector, trace mode, average count, average domain) is a long scroll inside the rail, and
the rail's own scroll then moves the whole card, header included.

### 3. The Measure key's rows wrap and its marker rows carry four controls each

[img/05-card-measure-markers.png](img/05-card-measure-markers.png): the "Marker →" action row holds seven buttons
(Center, Reference level, Peak, Next peak, Peak left, Peak right, Min) over four wrapped rows, then the Delta /
N dB down / Noise row breaks again at its dB field, then the Excursion row and the "Add at" row — eight wrapped rows
before the first marker row exists (`MeasureControls.svelte:151-188`, `.row { flex-wrap: wrap; }` at `:254-258`). Each marker row then draws the
name button, the rule text and four controls — a track checkbox, a Δ select, a trace select and a delete button
(`MeasureControls.svelte:191-234`) — and wraps the controls onto a second line (`:281-285`): five markers make ten
rows. The rule text ("next peak of M1") and the controls are the same information in two places.

### 4. The Traces tab shows every trace's parameters whether it draws or not

[img/07-card-traces.png](img/07-card-traces.png): six trace rows, each with Source, Detector, Mode and show —
three lines per row, eighteen lines for traces that mostly sit `blank` and draw nothing. `TracesControls.svelte:83-153`
renders all six rows unconditionally; the Show checkbox is disabled for a blank trace (`:148`) but the parameters stay
on screen. Below them the device's own rows (`:159-233`) and then the memory rows: [img/08-card-traces-memory.png](img/08-card-traces-memory.png)
shows MEM1–MEM4 as single nowrap rows — the `.slot` span has no `flex-wrap` (`TracesControls.svelte:334-339`) — that
the 17 rem card clips: Store, Clear and show fit and the Save button and the Load file input are cut off at the card
edge, and the rail scrolls on its y axis only (`Rail.svelte:130-136`), so two controls of every slot are unreachable.
The Store from select (`:235-246`) stands above the slot rows — img/08 shows the order — and the Math select
(`:273-287`) below them. The opened Traces key is
taller than the screen; [img/09-device-memory-full.png](img/09-device-memory-full.png) shows the card scrolled so that
the trace rows are cut mid-row at the top. This is the owner's point 2: an inactive trace should show no parameters.

### 5. Two tracking Peak markers sit on the same peak and their labels collide

[img/13-plot-two-peaks-same.png](img/13-plot-two-peaks-same.png): two `peak` markers, both tracking
(`doc/measurement.md` "Track": a `peak` marker searches the highest point on every frame), land on the same 100 MHz
tone; the plot draws one triangle with the two names on top of each other and the marker table lists two identical
rows (M1 and M2, 100 MHz, −40 dBm). The Measure key's Peak button adds an absolute peak every time
(`MeasureControls.svelte:163`), so the natural second marker is a duplicate. The owner's point 4.

### 6. The memory's plot label reads like a marker name

[img/15-plot-memory-labels.png](img/15-plot-memory-labels.png): a shown memory is drawn as a dashed line in its own
colour with its name at the right edge (`doc/webui.md` "Trace view": "a shown memory is drawn beside the live trace as
a dashed line in its own colour with its name (MEM1–MEM4)"), here `MEM1`; the markers of the same stream are named
`M1`, `M2`, … and drawn as triangles with their names on the plot (`doc/webui.md` "Trace view"; the plot draws the
triangles (`src/TracePlot.svelte:236-242`) and the memory label (`:210-216`) inside `drawMarkers` at `:201-249`, whose
`markerAt` hit area at `:273-294` is what click-to-activate would extend, and the table under the plot is
`src/TraceReadout.svelte`). In the marker table the two names
sit in adjacent columns — [img/15-plot-memory-labels.png](img/15-plot-memory-labels.png), row "M1 MEM1 100 MHz";
[img/09-device-memory-full.png](img/09-device-memory-full.png) shows the same memory label at the plot's right edge
while its markers still sit on T1 — and `MEM1` next to `M1` is one character apart. The names are fixed by
`doc/measurement.md` "Memory traces" ("MEM1–MEM4, not M1–M4"), so the collision is in the drawing and the table, not
in the naming. The owner's point 3.

### 7. One toolbar mixes three layers of the card

The key bar holds the device's parameter groups (layer 1), the layer-2 keys Measure and Traces
(`doc/webui.md` "Layer 2") and Details (the raw values list) in one wrapped row (`DeviceCard.svelte:124-136`), and
"More" is the catch-all for everything no tag names (`groups.ts:64-65`) — on the FSH the GPS receiver, the GPS
correction, the clock source and the input impedance (`plugins/fsh/src/schema.cpp`, untagged or tagged outside the
group order). A user looking for "where is the averaging count" has to know which of the eleven keys holds it: the
count is in Bandwidth as a device parameter and in the Traces tab as a layer-2 trace parameter
(`doc/measurement.md` "Traces", "Device trace modes").

## What the instruments do

Facts below are cited per instrument; the full source list is at the end.

### R&S FSH (handheld, the bench's FSH20/FSH3 family)

- Every hardware key opens one softkey menu, and the menus page into sub-menus: SETUP, SAVE/RECALL, MODE, MEAS, FREQ,
  SPAN, AMPT, SWEEP, BW, TRACE, LINES, MARKER and MKR each open a menu of their own
  (Operating Manual 1173.6275.12 §13 "Menu and Softkey Overview", pp. 370-378; the per-mode key lists repeat the same
  pattern per measurement application).
- Markers: pressing MARKER with no marker active activates the main marker and positions it on the maximum level; the
  marker input field opens (§5.2.6.2, p. 130). A marker list above the diagram shows all markers' positions and
  values and toggles with the "View List" softkey (§5.2.6.2, p. 130).
- A second marker is a **delta** marker placed on the **next maximum level**: "New Marker" activates a delta marker at
  the next maximum and adds it to the marker list relative to M1 (§5.2.6.3, pp. 130-131); pressing it several times
  adds more markers the same way. A delta marker becomes an absolute one with "Marker Type" (§5.2.6.4, p. 131).
- Moving and searching: the MKR key offers "Set to Peak", "Set to Next Peak" (the next highest level relative to the
  marker's current position) and "Set to Minimum" (§5.2.6.5, p. 131); the cursor keys move the marker by 10 % of the
  span, the rotary knob by one pixel, the number keys enter a position (§5.2.6.2, p. 130).
- Deleting: "Select Marker" then MARKER → "Delete Marker" → "Delete Selected" (§5.2.6.6, p. 132).
- Traces: the TRACE key opens the trace menu; the modes are Clear/Write, Average over 2-999 sweeps, Max Hold and Min
  Hold — Max Hold automatically activates the max peak detector, Min Hold the min peak one — and View (§5.2.5.1,
  p. 124). In network analyzer mode the trace menu's "Select Trace" softkey switches between trace 1 and 2 and only
  the active trace can be configured (§9.5.1.2).

### R&S Spectrum Rider FPH (handheld, same menu family)

- The same softkey-menu structure as the FSH: numbered menu overviews per function (file manager, channel power,
  occupied bandwidth, SEM menus) and a "Selecting the trace mode" section at p. 196 (FPH User Manual, TOC and trace
  chapter); "Max Hold" is an item of the trace menu.

### R&S FSW/FSWX (bench analyzer)

- The front panel carries one key per domain — [Freq], [Span], [Ampt / Scale], [Autoset], [BW], [Sweep], [Trace],
  [Trigger], [Marker], [Peak Search], [Marker Function] — and the [Trace] key "configures the measured data acquisition
  and the analysis of the measurement data" (User Manual 1179.6550.02 §3.4 "Instrument tour", p. 38). [Marker] sets
  and positions the absolute and relative markers; [Peak Search] performs the peak search for the active marker and
  activates marker 1 when none is active (same page). The [Marker] menu itself opens from that key and sets marker 1
  automatically to the maximum of trace 1 (§3.5.5, pp. 58-59).
- Traces are configured in one dialog reached two ways — "Overview" > "Analysis" > "Traces" or the softkey path
  [Trace] > "Trace Configuration" — where each trace gets a Mode and a Detector, blank traces are not displayed, and
  quick-config buttons ("Preset All Traces", "Max | Avg | Min") set several traces in one step
  (§4.9.1.2, p. 310; the field reference is §5.4.4.1, p. 1276).
- Peaks are shown as a **Marker Peak List** window dragged in from the evaluation bar in "Display Configuration" mode,
  with a threshold set in the [Marker] > "Marker Search" menu (§3.5.6, p. 60).
- The softkey menu can be hidden, and double-clicking its title shows a "Mini Front Panel" (§4.12.7.2, p. 462).

### Keysight FieldFox (handheld)

- Hardkeys open softkey menus that page deeper with a "More" softkey: from Mkr →/Tools, press **More**, then Marker
  Properties (SA mode only), or "press More, then Marker Search" (A-Series FieldFox User's Guide, "About Delta Markers"
  and "Signal Track Marker", pp. 746-747; "Overview of Softkey Menus", p. 694).
- Markers: six markers, each able to be a normal or a delta marker; a delta marker is created by pressing **Delta**,
  which fixes the reference marker in X and makes the new marker relative to it; "Continuous Peak Search Marker" is a
  marker mode of its own (same guide, pp. 746-747 and p. 324).
- Marker creation: "Press Marker to create or select a Normal or Delta marker" (same guide, SA mode "How to measure
  Noise with a marker", p. 227); the marker keys Marker 1…6 select an existing marker and create one when none exists
  ("How to use Audio Beep", p. 230).

### Keysight X-series

- **Not verified in this environment**: the search engines and the PDF extraction the research needed were blocked,
  and the Keysight asset pages that were fetched turned out to be other manuals (a multimeter guide). No fact about
  the X-series menu layout is stated here; the FieldFox and R&S entries above cover the same softkey family. Marked
  unverified per [research/README.md](README.md) house style.

### Siglent SSA3000X / SVA1000X

- Front-panel function keys are grouped by domain — Frequency/Span/Amplitude/Auto Tune, BW/Trace/Sweep/Detect/Trigger/
  Limit/TG/Demod, Marker/Marker→/Marker Fn/Peak, Meas/Meas Setup, System/Mode/Display/File — with separate "Menu
  Control Keys" that page the on-screen softkey menus (UserManual, §1.4 Tables 1-1/1-2, pp. 8-9).
- Markers: up to 8 (4 pairs), one active; per marker Select Marker, Select Trace (A-D), type Normal/Delta/Fixed/Off,
  Relative To and a Marker Table at the lower screen (§2.3.1, pp. 41-43, Fig. 2-10 p. 43); Marker Fn holds the noise
  marker, N dB bandwidth and frequency counter (§2.3.3, pp. 45-47).
- A separate Peak key: Peak→CF, Next Peak, Next/Left/Right Peak, Peak-Peak, Count Peak, a Peak Table of up to 16 peaks
  and a Search Config (threshold, excursion, peak type) (§2.3.4, pp. 48-49).
- Traces: A-D, each independently Clear Write / Max Hold / Min Hold / View / Average (1-99) / Blank, plus a Math menu
  (§2.2.2, pp. 29-31); the detector is its own front-panel key and menu, per trace (§2.2.3, pp. 31-32).
- Web UI: an embedded web server controls and monitors the instrument from any HTML5 browser; it is VNC-based with a
  configurable port, password and a view-only mode (§9.3.4 p. 164, §8.1.3.3 p. 136) — a remote desktop of the front
  panel, not a re-laid-out control surface.

### Rigol RSA3000 (GPSA/RTSA)

- Seven menu softkeys at the right side of the screen plus a dedicated Page up/down key for paging the menus; the
  same seven are F1-F7 with a keyboard (§1.7 Fig. 1-4/Table 1-1 p. 1-7, Table 1-5 p. 1-21).
- Menu groups: Basic Settings (FREQ, SPAN, AMPT), Sweep and Function (BW, Sweep, Trigger, Trace, TG), Measurement
  Settings (Meas, Meas Setup), Marker Measurement (Marker, Marker To, Marker Function, Peak) (TOC ch. 2, p. IX).
- Traces: up to 6 with fixed colours, Trace Type Clear Write/Average/Max Hold/Min Hold, Detector Type inside the same
  Trace menu, and Trace Update/Trace Display on-off pairs (pp. 2-26-2-28).
- Markers: Marker menu with types incl. delta pairs, Marker Table at the lower screen, Marker All Off; Marker To and
  Marker Function submenus (pp. 2-66 ff., table pp. 2-71-2-72); Peak menu with Peak Config, a paged Peak Table with
  sort and readout options (pp. 2-79-2-83).
- Web UI: an LXI webpage at the instrument's IP showing identity and a password-protected network settings page — not
  a control surface (ch. 7, pp. 7-4-7-5).

### Signal Hound Spike (software)

- Control panels are dockable: moved, stacked, tabbed on each other or side by side by dragging their title bars, and
  hidden entirely with Edit → Hide/Show Control Panels (Spike Software User Manual, "The Control Panels", "Edit
  Menu").
- Sweep mode shows a Sweep Settings panel (Frequency / Amplitude / Bandwidth / Acquisition, the detector living in
  Acquisition) and one Measurements panel holding up to 9 markers (select one, type Normal/Noise/Channel Power/N dB,
  Place On trace, Update, Active, Peak Search, Delta, To Center Freq, To Ref Level, Peak Left/Right, Min Peak, Next
  Peak), the trace math and the display line ("Marker Controls", "Trace Controls", "Trace Math Controls").
- Traces: up to 6, per-trace Type Off / Clear & Write / Max Hold / Min Hold / Min-Max Hold / Average with count, plus
  Color, Copy To, Update, Hidden, Clear and CSV export ("Trace Controls").
- Peak Table of up to 99 peaks with threshold and excursion ("Peak Table").

### tinySA and the tinySA-App

- The tinySA screen divides into five areas: info panel left, marker info top, scan info bottom, measurement panel
  middle, menu right; the menu appears on touch or jog and its submenu buttons carry a small arrow (tinySA wiki,
  Main.ScreenInfo).
- The Ultra menu tree puts trace selection and trace processing on one page (TRACE n, ENABLE, FREEZE, CALC state,
  NORMALIZE, SUBTRACT …) and markers behind MODIFY MARKER: select one of four, set type DELTA/NOISE/TRACKING and its
  trace, then a SEARCH submenu with PEAK SEARCH, PEAK n, PEAK EXCURSION, TRACKING L→R and DELETE; MARKER OPS then
  offers →START/→STOP/→CENTER/→SPAN/→REF LEVEL (wiki, TinySA4.MenuTree).
- The tinySA-App groups the analyzer page into sections Sweep / Receiver / Trace, the Trace section holding the mode,
  the average count and three trace memories M1-M3 with Store/Load/Save/Clear (wiki, Main.TinySAApp §Spectrum
  analyzer) — note the app uses M1-M3 for memories and no marker names at all.
- Markers in the app: double-click the graph to add one, click to select and drag, arrow keys nudge; buttons under the
  graph Add / To peak / Delta / Delete / Clear all and an optional marker list under the graph (View → Marker list);
  right-click offers Show max/min marker and Start/Center/Stop here (wiki, Main.TinySAApp §Markers, §Using the graph).

### GQRX, SDR++, SDRangel (SDR software)

- GQRX: the receiver controls live in Qt docks on the right — Input Controls, Receiver Options and FFT settings
  tabified together, Audio and RDS below — every dock has a View-menu toggle and a Ctrl+letter shortcut; the Receiver
  Options dock is a narrow 280 px column of grouped controls whose deeper options open in separate dialogs
  (`dockrxopt.ui`: mode, filter presets, squelch, AGC, noise blankers, each with a "..." button) (gqrx sources,
  `mainwindow.cpp`, `mainwindow.ui`, `qtgui/dockrxopt.ui`). Two markers A and B on the spectrum with their Δ readout
  in the top bar, Ctrl+K toggles them (`qtgui/plotter.h`, `mainwindow.cpp`).
- SDR++: the whole GUI is one Dear ImGui window; the left control column is hidden by a hamburger button and its width
  persists; each menu section is a collapsing header whose open/closed state persists, and module sections draw an
  enable/disable checkbox on the header that stays operable while the section is closed; sections are reorderable by
  dragging (sdrpp sources, `core/src/gui/widgets/menu.cpp`, `main_window.cpp`). A narrow right strip holds the
  spectrum zoom/range sliders (`main_window.cpp`).
- SDRangel: named docks with vertical (East) tabs; markers live in one "Spectrum Markers" dialog with three marker
  groups in tabs, per-marker show toggle, colour and power mode, a reference marker at index 0 and a "find peaks"
  mode (`sdrgui/gui/spectrummarkersdialog.ui`, `mainwindow.ui`).

### LibreVNA-GUI

- Markers are a multi-selection **table** with the buttons "Add marker", "Add markers to all traces" and "Delete
  marker" (Qt model/view widget, `Software/PC_Application/LibreVNA-GUI/Traces/Marker/markerwidget.ui`).
- Traces are a single-selection, drag-reorderable **row list** with Add / Delete / Import / Export / Edit and a
  per-trace edit dialog (`Traces/tracewidget.ui`); settings-style widgets include a toggle switch and a unit-aware
  numeric edit (`CustomWidgets/toggleswitch`, `siunitedit`).

### The pattern guidance

- **Accordion**: W3C WAI-ARIA Authoring Practices, "Accordion" — header buttons with `aria-expanded`/`aria-controls`,
  Enter/Space to expand, all headers stay in the page tab sequence; accordions "reduce the need to scroll when
  presenting multiple sections" (w3.org/WAI/ARIA/apg/patterns/accordion/).
- **Tabs**: NN/g, "Tabs, Used Right" — tabs need wide layouts, few tabs, short labels and simultaneously-viewable
  panels; an overflowing tab bar becomes a carousel that hides tabs; "Tabs Versus Accordions" — accordions win on
  limited screen space and short content (nngroup.com/articles/tabs-used-right/).
- **Switches**: NN/g, "Toggle-Switch Guidelines" — a toggle takes effect immediately and its label should describe the
  on state; Apple HIG "Toggles" — a switch inside a list row for two opposing states, checkboxes instead of switches
  when the settings form a hierarchy (nngroup.com/articles/toggle-switch-guidelines/, developer.apple.com/design/human-interface-guidelines/toggles).
- **Menus and depth**: Apple HIG "Menus" — restrict submenus to a single level and start a new menu when one passes
  about five items; HIG "Settings" — keep task-specific options on the screen they affect (developer.apple.com/design/human-interface-guidelines/menus, /settings).
- **Keyboard**: WAI-ARIA APG "Tabs" (arrows between tabs, wrap), "Menu button"/"Menubar" (Escape closes and returns
  focus to the invoker, printable characters type ahead) and "Developing a Keyboard Interface" (Tab between
  components, arrows inside composite widgets, focus visible and predictable) (w3.org/WAI/ARIA/apg/patterns/*).
- **Marker tables**: Siglent §2.3.1.8 p. 43 and Rigol pp. 2-71-2-72 (a table of marker rows at the lower screen),
  Spike "Peak Table" ≤ 99, LibreVNA marker table widget, SDRangel Spectrum Markers dialog, tinySA-App marker list —
  every surveyed tool that has more than two markers shows them as a table or list, not only as plot labels.

## The patterns that matter for a narrow panel

- **One open section, header carries the state.** Every surveyed narrow layout either tabs or collapses; the accordion
  guidance and the SDR++ menu both keep the *structure* visible while one part is open, and SDR++ additionally keeps
  the per-section master switch on the collapsed header — exactly the owner's point 2 for traces and memories.
- **Depth by paging, not by wrapping.** Rigol's seven softkeys plus a Page key, Siglent's Menu Control Keys and the
  FSH's per-key menus with "More"/submenus all keep one row of keys visible and page the rest; HIG's single-level
  submenu rule is the same idea in menu form.
- **Per-item rows with a master switch and collapsed details.** Spike's Measurements panel selects one of nine markers
  and applies actions to it; Siglent selects one of eight; the tinySA selects one of four; LibreVNA and SDRangel use
  tables. None of them gives every marker four inline controls at once.
- **The marker table is where markers live.** Plot labels show the active marker and the name only; the table shows
  kind, trace, readout and delta (Siglent, Rigol, Spike, LibreVNA, SDRangel).
- **Peaks chain, they do not repeat.** FSH's "New Marker" places the next marker on the *next* maximum; FSW's Marker
  Peak List and the Siglent/Rigol/Spike peak tables rank peaks; FieldFox has a continuous peak-search marker mode. No
  surveyed instrument lets a second peak search land on the same peak silently.
- **Memories keep their own namespace and their own row.** The tinySA-App memories are M1-M3 *inside the Trace
  section*; Siglent's trace math and Rigol's memory traces live in the trace menu; none of them draws a memory label
  that can be read as a marker name.

## Layout options

All three options keep the owner's point 1 (one key/section open at a time), keep the card's header (name, colour,
control, Run/Stop, Single, status strip) as it is, and keep the rail's own scroll. Mockups are ASCII at the rail's
width; `[on]` marks the open section, a master switch is drawn as `[≡]`-style toggle at the header's right.

### Option A — paged key bar, accordion sections inside

The key bar becomes at most two rows with page arrows (the Rigol Page-key idea): page 1 the device's groups, page 2
Measure, Traces, More, Details. The opened key's content becomes accordion sections per sub-area (for Traces: one
section per trace and per memory with the master switch on the header). Fields stay stacked as today.

```
tinySA card, page 1 of 2                       FSH card, page 1 of 2
┌──────────────────────────────┐               ┌──────────────────────────────┐
│ ● Sim analyser · sim-1   ⟳  │               │ ● FSH20 · 55/030         ⟳  │
│ [continuous] Stop Single     │               │ [cal on] Stop Single         │
│ status strip                 │               │ status strip                 │
│ ‹ FREQUENCY BANDWIDTH AMPL… │               │ ‹ FREQ BW AMPL SWEEP TRIG…  │
│   SWEEP MORE  (page 1/2) ›  │               │   TRANSD POS MORE (page 1/2) ›│
│ [on] Frequency      88–108M │               │ [on] Frequency      88–108M  │
│      Start      [ 88 MHz ]  │               │      Start      [ 88 MHz ]   │
│      Stop       [108 MHz ]  │               │      Stop       [108 MHz ]   │
│ [ ] Bandwidth                │               │ [ ] Bandwidth                │
│ [ ] Amplitude                │               │ [ ] Amplitude                │
└──────────────────────────────┘               └──────────────────────────────┘
Traces key open (both): one section per trace, master switch on the header
┌──────────────────────────────┐
│ [on] Traces                  │
│  [≡] T1  trace[1] · max hold │   ← open: Source/Detector/Mode/Count inside
│  [ ] T2  blank               │   ← closed: no parameters at all (point 2)
│  [ ] T3  blank               │
│  [≡] MEM1 stored 12:03 · T1  │   ← open: Store from/Save/Load/Math inside
│  [ ] MEM2 empty              │
└──────────────────────────────┘
```

Pros: the key bar stops wrapping (page arrows); the schema's groups stay recognisable as analyzer keys; the Traces
tab becomes readable (point 2, 4) without touching the layer-2 model. Cons: two pages of keys are still two rows of
buttons to learn; a group with many fields still scrolls; the page indicator is extra chrome; FSH page 1 still holds
eight keys and wraps if the rail narrows further.

### Option B — accordion stack, the headers carry the values (recommended)

No key bar at all. The card body is a vertical stack of accordion sections: one per schema group (Frequency,
Bandwidth, Amplitude, Sweep, Trigger, Transducers, Position, More — only those the schema fills), then Measure,
Traces, Details. Each header shows the section's name and its current values in one line (`Frequency 88–108 MHz ·
span 20 MHz`), so the card reads as a status sheet even with everything closed; one section open at a time (point 1);
Escape closes it (existing rule). Inside Traces, one section per trace and per memory with the master switch on the
header (point 2). Measure holds a compact marker table (point 4). The rail's column scroll is the only scroll.

```
tinySA card                                FSH card
┌──────────────────────────────┐         ┌──────────────────────────────┐
│ ● Sim analyser · sim-1   ⟳  │         │ ● FSH20 · 55/030         ⟳  │
│ [continuous] Stop Single     │         │ [cal on] Stop Single         │
│ status strip                 │         │ status strip                 │
│ [on] Frequency  88–108M·20M │         │ [ ] Frequency  88–108M·20M  │
│    Start       [ 88 MHz ]   │         │ [ ] Bandwidth  RBW 3k·VBW 1k │
│    Stop        [108 MHz ]   │         │ [ ] Amplitude  −30 dBm·10 dB │
│    Center      [ 98 MHz ]   │         │ [ ] Sweep      auto·100 ms   │
│    Span        [ 20 MHz ]   │         │ [ ] Trigger    ext           │
│    Points      [ 1001 ]     │         │ [ ] Transducers  1 on        │
│ [ ] Bandwidth  RBW 30k      │         │ [ ] Position   Low · 8       │
│ [ ] Amplitude  −30 dBm      │         │ [ ] More       gps on …      │
│ [ ] Sweep      auto          │         │ [ ] Measure    M1 M2 M3      │
│ [ ] Trigger               │         │ [ ] Traces     T1 max, MEM1  │
│ [ ] More       mode…        │         │ [ ] Details                 │
│ [ ] Measure    M1           │         └──────────────────────────────┘
│ [ ] Traces     T1, MEM1     │         Headers carry the state: the card
│ [ ] Details                │         is a sheet; one section open at a time.
└──────────────────────────────┘
```

Pros: no wrapping anywhere — one section per row, however many the schema fills; the header values answer "what is
the device set to" without opening anything (the FSH's eleven keys become eleven one-line rows that all fit the rail's
scroll); sections scale from the tinySA's six to the FSH's eleven without a page indicator; the master switches of
point 2 sit on the trace/memory headers where SDR++ already does it; keyboard follows the APG accordion contract
(Tab through headers, Enter/Space to open, Escape to close) and the existing plot keys are untouched. Cons: the card
grows taller when everything is closed (eleven rows ≈ 4 rem, less than today's three key rows plus an open group);
the group names lose the analyzer-key look; users who know softkeys must relearn where Measure lives (it is still a
row, just not a button); a schema with two groups of the same tag order shows two rows with similar names.

### Option C — two-level drill-down: one domain row, sub-keys inside

One row of four to five domain buttons (Freq+BW+Amplitude as "Settings", Sweep+Trigger, Measure, Traces, More+Details
as "System"); the opened domain shows its own sub-key row inside the panel (the FieldFox "More" idea, HIG's single
submenu level), and the fields follow. Traces keeps accordion sections inside its domain.

```
tinySA card                                FSH card
┌──────────────────────────────┐         ┌──────────────────────────────┐
│ ● Sim analyser · sim-1   ⟳  │         │ ● FSH20 · 55/030         ⟳  │
│ [continuous] Stop Single     │         │ [cal on] Stop Single         │
│ status strip                 │         │ status strip                 │
│ [on] Settings  Sweep  Mk  Tr │         │ [on] Settings  Sweep  Mk  Tr │
│    sub: Freq  BW  Amp        │         │    sub: Freq  BW  Amp  Trig  │
│    Start   [ 88 MHz ]        │         │    sub: Freq  BW  Amp  Trig  │
│    Stop    [108 MHz ]        │         │    Transd  Pos  More         │
│ [ ] Sweep                    │         │    Start  [ 88 MHz ]         │
│ [ ] Measure                  │         │    Stop   [108 MHz ]         │
│ [ ] Traces                   │         │ [ ] Sweep   [ ] Measure       │
│ [ ] System (More, Details)   │         │ [ ] Traces  [ ] System        │
└──────────────────────────────┘         └──────────────────────────────┘
```

Pros: the outermost row never wraps (four to five short buttons); depth is explicit and matches the handheld's
hardkey→softkey→More habit; fewer visible rows than B when closed. Cons: two taps to reach anything (the domain and
then the sub-key), which is the opposite of the accordion's visible structure; the domain grouping is ours, not the
schema's, so a new tag needs a grouping decision; HIG's rule against deep submenus makes the sub-key row the only
safe depth and the "Settings" domain then holds up to nine fields of its own; more state to persist (which domain,
which sub-key) than A or B.

## Recommendation

**Option B**, the accordion stack with value-carrying headers, plus the marker and memory changes below. It is the
only option that removes the wrapping without a page indicator (point 5), it puts the master switch exactly where the
owner asks (point 2), it keeps one section open at a time (point 1), and its keyboard contract is the one the WAI-ARIA
accordion pattern already describes. Option A is the safe fallback if the owner wants the analyzer keys to stay
buttons; Option C is rejected for its extra tap depth.

### Point 4 — what a second peak marker does, and the marker workflow

The rule the instruments converge on: a peak search **chains**, it does not repeat (FSH "New Marker" at the next
maximum, §5.2.6.3; FSW Marker Peak List and the peak tables rank peaks; FieldFox's continuous peak-search marker).
The proposal, in the order a user meets it:

- **Add.** The Measure section holds one primary control, **Add marker**, plus a small kind menu (Peak, Next peak,
  Min, N dB down, Noise, At frequency). The primary control follows the chain rule: the first marker added on a trace
  is a `peak`; every further marker added on the same trace while a tracking `peak` marker exists there is added as a
  `next_peak` of the highest-numbered tracking peak marker on that trace — so the n-th tracking peak marker takes the
  n-th highest peak (the owner's first example), using the kinds that already exist in `doc/measurement.md` "Markers"
  and no protocol change. The kind menu keeps the absolute `peak` for a user who wants it, and then the marker table
  flags the duplicate: a tracking `peak` marker whose x equals another tracking `peak` marker's x on the same trace
  shows the warning `same peak as M1` beside it (a readout warning, like the existing ones, drawn from the frame's
  markers). Double-click on the plot adds a fixed `x` marker at the clicked x (the tinySA-App pattern); a single click
  keeps moving the active marker as today.
- **Move.** Drag on the plot (existing), `←`/`→` and Shift for a tenth of the window (existing, `doc/webui.md`
  "Keyboard"), the At frequency field (existing), Marker → Center and Reference level (existing).
- **Switch.** Click the marker's name button in its Measure-section row (existing, `MeasureControls.svelte:193`; the
  readout table under the plot lists the markers but has no click handler today, and switching stays in the Measure
  section) or click its triangle on the plot (new: a click inside the triangle's hit area activates instead of
  placing). `↑`/`↓` stay Peak right/peak left from the active marker.
- **Delete.** The row's × (existing) or `Delete` (existing). Removing a marker keeps the chain: the next `next_peak`
  of the removed marker is dropped as today (`doc/webui.md` "Measure key").
- **Not found** when the span leaves a marker stays, as the owner requires.

The marker table itself becomes the compact one-row-per-marker list of Option B's Measure section: name, kind and rule
in one text (`M2 next peak of M1, tracking`), trace/MEM chip, readout `100 MHz −40 dBm`, and the four controls of
today's row (track checkbox, Δ select, trace select, ×) collapse into the row's overflow: the row shows the readout
and, for the active marker only, an edit line under it with kind, track, Δ and trace. The plot keeps drawing every
marker's triangle and name (existing), so the table is the control surface and the plot the readout.

### Point 3 — the memory's plot label

Keep the names MEM1–MEM4 (`doc/measurement.md` fixes them) and change the drawing: the memory's series label on the
plot is drawn as a small chip in the memory's colour with a square glyph (`▪ MEM1`) at the right edge, the marker
labels keep the triangle glyph, and in the marker table the trace column shows `MEM1` as a coloured chip in the same
square glyph style, never as bare text next to a bare `M1`. Under an applied math, or when the slot is not shown, no
memory label is drawn (existing rule). The alternative — renaming the plot label to something else (`mem1`, `M·1`) —
is rejected: it would break the name rule of `doc/measurement.md` for a drawing change.

### Point 5 — scaling tinySA → FSH → RSA

The stack's row count is the schema's: six sections on the tinySA (Frequency, Bandwidth, Amplitude, Sweep, Trigger or
More, Measure/Traces/Details), eleven on the FSH, and the RSA's extra streams add sections only if their tags fill a
group (`groups.ts` already drops empty groups). The header's one-line value summary is built from the same tag table,
so no device code enters the card (`doc/webui.md`: the card is built from the schema).

### Changes implied in the documents (listed, not applied)

- `doc/webui.md`, "Screens" (device card): the key toolbar is replaced by the accordion stack; header value summary;
  one section open at a time and Escape; the keyboard list gains Tab/Enter/Space on section headers and the plot's
  triangle-click activation.
- `doc/webui.md`, "Placing and dragging": a double-click on the plot adds a fixed `x` marker at the clicked x while a
  single click keeps placing or moving the active marker, and a click on a marker's triangle activates it.
- `doc/webui.md`, "Layer 2" (Measure key): the Add-marker chain rule and the kind menu; the marker table's compact
  row and its overflow edit line; the duplicate-peak warning.
- `doc/webui.md`, "Layer 2" (Traces key) and "Trace view": one section per trace and per memory with the master
  switch on the header, an inactive trace showing no parameters; the memory's plot label chip and the marker table's
  trace chip.
- `doc/measurement.md`, "Markers": a clarification paragraph that consecutive tracking peak markers on one trace are
  expected to chain through `next_peak`, and the `same peak as M1` readout warning for two tracking peaks on one x.
- `doc/measurement.md`, "Memory traces": no semantic change; the label drawing is referenced from webui.md only.

### Implementation steps (sized like the plan's steps)

| Step | Scope | Verification |
| --- | --- | --- |
| W1a | DeviceCard.svelte: the key toolbar becomes the accordion stack with value headers; one section open, Escape; Rail unchanged | e2e `softkeys.spec.ts`, `panel.spec.ts` updated; unit `panel.test.ts`/`rail.test.ts` for the header summaries |
| W1b | TracesControls.svelte: per-trace and per-memory accordion sections with the master switch; blank/empty sections show no parameters | e2e `traces.spec.ts`, `memory.spec.ts` updated |
| W1c | MeasureControls.svelte + lib/measure.ts: Add-marker chain rule, kind menu, compact marker table with overflow edit line, duplicate-peak warning; webui.md and measurement.md paragraphs | e2e `markers.spec.ts`, `measure.spec.ts`; unit `measure.test.ts` for the chain rule and the warning |
| W1d | TracePlot.svelte / TraceReadout.svelte: memory label chip, marker triangle click-to-activate (the `markerAt` hit area), trace chip in the table | e2e `markers.spec.ts`, `traces.spec.ts` screenshots updated |
| W1e | Docs: the listed webui.md and measurement.md changes; plan.md tick if the owner accepts | doc review |

Each step is one component plus its specs, like the plan's P5l/P6 steps; W1a must land before W1b–W1d because they
move into the new sections.

## Review log

| Round | Score | Fixes applied |
| --- | --- | --- |
| 1 | 88/100 | FSH page citations corrected to the manual's own convention (§5.2.6.2 p. 130, §5.2.6.3 pp. 130-131, §5.2.6.4 p. 131, §5.2.6.6 p. 132); FSW §3.4 key table p. 38; key and row counts corrected to the screenshots (sim eight keys, tinySA nine, the Marker → buttons over four rows and eight wrapped rows before the first marker); the memory rows described as clipped nowrap rows instead of wrapped ones; the Switch bullet names the Measure-section name button; the double-click change added to the implied webui.md changes. The reviewer's "invented softkey quote" (FieldFox "press More, then Marker Properties") was checked against the fetched guide and is a false positive: the text is there, wrapped across two PDF lines (`FF_A_UM.txt:27854-27855`), so the quote stands. |
| 2 | 92/100 | FSW §4.9.1.2 cited p. 310 and §3.5.6 p. 60 (the start pages were off by one under the manual's footer convention); the softkey-bar / Mini Front Panel fact now cites §4.12.7.2 p. 462; the "M1 MEM1" marker-table row now cites img/09 and img/15 (img/06 shows "M1 T1"); the triangles' drawing is attributed to TraceView.svelte and the table to TraceReadout.svelte; the chip row is described as above the keys; the FSH trace-mode list gains View and the min-peak detector note; the "Select Trace" quote is re-cited to the network analyzer chapter §9.5.1.2; the More catch-all is cited at groups.ts:64-65 and :77; the FieldFox quote marks "(SA mode only)" outside the quotation; the two uncited tinySA wiki pages are dropped from Sources. |
| 3 | 94/100 | The triangles and the memory label are attributed to the paint code in `TracePlot.svelte:194-216` and its `markerAt` hit area at `:272-292` (TraceView only passes the markers), and W1d names those files; the Store from select is described as standing above the slot rows and Math below; the FieldFox marker-creation quote is cited to SA mode "How to measure Noise with a marker", p. 227; the positional claim "a bar under the display" for the FSW softkey menu is dropped; the Sources FSW ranges corrected to §3.4 pp. 34-38 and §4.9.1.2 pp. 310-311; the round-1 log line's scratch citation corrected to `FF_A_UM.txt:27854-27855`. |
| 4 | 93/100 | The `drawMarkers` range corrected to the verified lines (triangles `:236-242`, memory label `:210-216`, function `:201-249`, `markerAt` `:273-294`); the Marker 1…6 fact re-cited to its own section, SA mode "How to use Audio Beep", p. 230, leaving p. 227 for the "Press Marker to create or select…" sentence alone. |
| 5 | 94/100 | The "M1 MEM1 100 MHz" row is cited to img/15 alone; img/09 is cited only for the memory label at the plot's right edge with the markers on T1. |
| 6 | 96/100 | No fixes needed: the round-5 fix verified against img/09 and img/15, and the full check set passed with no issue at minor or above. Loop closed at ≥ 95. |

## Sources

The four R&S and Keysight handheld/bench manuals were fetched as text during this research (2026-12-15) and are
cited by manual number, section and page; the fetched copies sit in the untracked scratch directory
`~/Dokumenty/strata/research-scratch/` (`FSH4_OM.txt`, `FPH_UM.txt`, `FSW_UM.txt`, `FF_A_UM.txt`) and are not part of the repository:

- R&S FSH Operating Manual 1173.6275.12 (FSH3/FSH4 family), §5.2.5, §5.2.6, §13.
- R&S Spectrum Rider FPH User Manual, TOC and trace chapter, p. 196.
- R&S FSWX User Manual 1179.6550.02, §3.4 pp. 34-38 (the key table on p. 38), §3.5.5-3.5.6 pp. 58-60, §4.9.1.2
  pp. 310-311, §4.12.7.2 p. 462, §5.4.4.1 p. 1276.
- Keysight N9927-90020 A-Series FieldFox User's Guide, pp. 324, 694, 746-747.
Siglent SSA3000X/SVA1000X UserManual — https://siglentna.com/download/19009/ (§1.4, §2.2, §2.3, §8.1, §9).
Rigol RSA3000 User Guide EN — https://beyondmeasure.rigoltech.com/acton/attachment/1579/f-084d/1/-/-/-/-/RSA3000_UserGuide_EN.pdf (§1.7, ch. 2, ch. 7).
Signal Hound Spike Software User Manual — https://signalhound.com/sigdownloads/Spike/docs/html/index.html.
tinySA wiki — https://tinysa.org/wiki/pmwiki.php?n=Main.ScreenInfo, ?n=TinySA4.MenuTree, ?n=Main.TinySAApp.
GQRX sources — https://github.com/gqrx-sdr/gqrx (`src/applications/gqrx/mainwindow.cpp`, `mainwindow.ui`,
`src/qtgui/dockrxopt.ui`, `plotter.h`).
SDR++ sources — https://github.com/AlexandreRouma/SDRPlusPlus (`core/src/gui/widgets/menu.cpp`,
`core/src/gui/main_window.cpp`); site https://sdrpp.org/.
SDRangel sources — https://github.com/f4exb/sdrangel (`sdrgui/mainwindow.ui`, `sdrgui/gui/spectrummarkersdialog.ui`).
LibreVNA-GUI sources — https://github.com/jankae/LibreVNA (`Software/PC_Application/LibreVNA-GUI/Traces/Marker/markerwidget.ui`,
`Traces/tracewidget.ui`, `LibreVNA-GUI.pro`).
W3C WAI-ARIA Authoring Practices — https://www.w3.org/WAI/ARIA/apg/patterns/accordion/, /tabs/, /menubar/,
/menubutton/, /practices/keyboard-interface/.
Nielsen Norman Group — https://www.nngroup.com/articles/tabs-used-right/, /articles/toggle-switch-guidelines/.
Apple Human Interface Guidelines — https://developer.apple.com/design/human-interface-guidelines/toggles, /menus, /settings.