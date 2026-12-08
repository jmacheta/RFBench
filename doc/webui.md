# Web UI

The web UI is a browser application in `webui/`, served by `rfb serve`. It talks to the server only through
[the protocol](protocol.md) and knows nothing about particular devices: it renders whatever schema a device sends.

## Stack

- Svelte 5 with TypeScript, built by Vite into static files; CMake runs the build when it finds Node.js ≥ 22 and copies the
  output into the build tree, where `rfb serve` finds it.
- Plots: uPlot (canvas, fast for traces of tens of thousands of points).
- Tests: Vitest for units, Playwright with headless Chromium for end-to-end tests against `rfb serve` and the sim plugin.

## Screens

- **Devices**: the result of discovery and the open devices; open a device; shows who controls each.
- **Device**: the device panel and its plots side by side.
  - The panel is built from the schema: one section per group (nested by `parent`), in schema order.
  - Control per parameter type: `boolean` switch; `integer`/`real` number field with unit and, when `range` exists, a slider
    (logarithmic when `log_scale`); `allowed` values as a select; `choice` select; `text` field; `table` editable table;
    arrays and bytes read-only views. A parameter with `auto_of` is drawn as an "auto" switch beside its value, which is
    read-only while auto is on. `read` access: read-only display.
  - A value is sent on Enter or when the control loses focus; the control shows the read-back value from the response, and a
    `coerced` or `rejected` outcome is shown beside it.
  - Actions are buttons; `prompt` is shown in a confirmation dialog first; a long action shows its progress and a Cancel
    button when `cancellable`.
  - A busy device shows "busy until hh:mm:ss" and a countdown; writes made meanwhile are shown as pending.
  - Without the control token the panel is read-only and offers "Take control".
- **Plots**: one plot per stream: x axis with its unit (Hz scaled to kHz/MHz/GHz), y axis with its unit, the trace, and the
  provenance of the shown frame (RBW, detector, trace mode, …) under the plot. Frames whose settings sequence is older than
  the last write are drawn greyed until a valid one arrives.
