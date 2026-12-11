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
  CTest passes the path of `rfb` in the environment variable `RFBENCH_RFB` (`$<TARGET_FILE:rfb>`); Playwright's `webServer`
  starts `$RFBENCH_RFB serve --port 18080 --webui <build webui dir>`, which loads the sim plugin from `rfb`'s `plugins/`.

## Screens

- **Devices**: the result of discovery and the open devices; open a device; shows who controls each.
- **Device**: the device panel and its plots side by side.
  - The panel is built from the schema: one section per group (nested by `parent`), in schema order.
  - Control per parameter type: `boolean` switch; `integer`/`real` number field with unit and, when `ranges` has one entry, a slider
    (logarithmic when `log_scale`); `allowed` values as a select; `choice` select; `text` field; `table`, arrays and bytes
    read-only views (editors come after M1). A parameter with `auto_of` is drawn as an "auto" switch beside its value, which is
    read-only while auto is on. `read` access: read-only display.
  - Number fields take an SI prefix (`p n u µ m k M G T`) and an optional unit equal to the parameter's unit, case-insensitive:
    `100M`, `100 MHz`, `100mhz`, `2.4G`, `1.5k`, `433.92 M`, `1e6` and `-30` all parse. In a field whose unit is `Hz`, `m` and `M`
    both mean mega; in any other unit `m` is milli. A unit with `dB` in it (`dB`, `dBm`) takes no prefix. The field shows its
    value with a prefix chosen so 1 ≤ |mantissa| < 1000, up to 9 significant digits and trailing zeros dropped, then the unit:
    `100 MHz`, `433.92 MHz`, `2.4 GHz`, `999 Hz`, `200 ms`; `dB` units stay plain (`-30 dBm`). A value of an empty unit stays
    plain when it is an integer (`450`); a non-integer of an empty unit takes the prefix rule with no unit appended; 0 shows
    plain whatever the unit. Integer parameters still reject fractions after the prefix is applied.
  - A value is sent on Enter or when the control loses focus; the control shows the read-back value from the response, and a
    `coerced` or `rejected` outcome is shown beside it.
  - Actions are buttons; `prompt` is shown in a confirmation dialog first; a long action shows its progress and a Cancel
    button when `cancellable`.
  - A busy device shows "busy until hh:mm:ss" and a countdown; writes made meanwhile are shown as pending.
  - Without the control token the panel is read-only and offers "Take control".
  - "Refresh" reads all values (`device.read` with empty `ids` and `refresh: true`) and shows them.
- **Plots**: one plot per `trace` stream, one line per channel (complex channels as magnitude in dB until layer 2 offers
  formats; `iq` streams and 2-D frames are not plotted before P6): x axis with its unit (Hz scaled to kHz/MHz/GHz), y axis
  with the channel unit, and the
  provenance of the shown frame (RBW, detector, trace mode, …) under the plot. Frames whose settings sequence is older than
  the last write are drawn greyed until a valid one arrives. A plot redraws at most once per animation frame with the newest
  frame only: frames that arrive between two redraws are dropped, so a stream faster than the display costs the main thread
  no more than the display's rate.
- **Level axis**: the plot's y range is `ref_level − display_range … ref_level`, from the device values whose parameters
  carry the tags `spectrum.ref_level` and `spectrum.display_range`, and it updates when those values change. An "Autoscale"
  checkbox per plot (off by default) lets uPlot scale to the data instead; a device that does not carry both tags autoscales.
- **Values list**: below panel and plots, the device's values as a plain list; number values show with the SI-prefix
  formatting of the number fields.

## Tests

- Vitest, in `webui/src/lib/`: `format.test.ts` covers `parseQuantity` (every example above; `m` as mega in a `Hz` unit and
  as milli in another; invalid text; a prefix on a `dB` unit is invalid) and `formatQuantity` (every example above), and
  `plot.test.ts` the level-axis helper (the two tags → the range, or null when a tag is missing).
- Playwright, in `webui/e2e/`: on `sim:analyzer`, typing `100M` into Center shows `100 MHz` in the field and sends
  100000000; the plot's y range (`data-y-min`/`data-y-max`, as `data-x-*`) equals `ref_level − display_range … ref_level`,
  follows a write of `ref_level`, and the Autoscale checkbox changes it; `responsiveness.spec.ts` runs the sim at its
  fastest stream (~100 frames/s) and asserts a Center write shows within 200 ms and that the plot redraws at most once per
  animation frame with the newest frame only.
- The protocol client and the plots keep debug marks behind `window.__rfb_perf` (off by default: no flag, no measurement);
  they time the decode and the plot per frame and count the redraws, which the responsiveness test reads to assert the
  redraw rate.
