<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import PlotBadges from "./PlotBadges.svelte";
  import ZoomButtons from "./ZoomButtons.svelte";
  import ReadoutCorner from "./ReadoutCorner.svelte";
  import { plot_axis_size, plot_label_size, plot_padding_right } from "./lib/waterfall";
  import { cornerRows, frameX, type LimitCorner, type MarkerSetting, type MeasurementHeadline } from "./lib/measure";
  import { formatSI, levelText, pointSpacing } from "./lib/format";
  import { keyAction, key_help, type KeyAction, type KeyContext } from "./lib/keys";
  import { axisScale, drawFailing, failingPoints, tickTexts, type PlotUnit } from "./lib/plot";
  import type { DeviceSession } from "./lib/session.svelte";
  import AxisControl from "./AxisControl.svelte";
  import type { Underlay } from "./lib/spectral2d";
  import { drawClipSigns, type Range } from "./lib/axis";

  // One plot of a trace view: the uPlot instance of one PlotUnit, the markers drawn on it, and the pointer and keyboard
  // interaction; the view computes the units and applies what a click or a key asks for.
  let {
    session,
    unit,
    scheme,
    underlay = undefined,
    sweeps = false,
    stale,
    streamId,
    label,
    markers,
    activeId,
    frameXUnit,
    limits,
    measurement,
    onDown,
    onMove,
    onKey,
    onMenu,
    onScale,
    register,
    onRange,
    onFit,
    onAutoRange,
    onResetRange,
  }: {
    session: DeviceSession;
    unit: PlotUnit;
    scheme: "light" | "dark";
    underlay?: Underlay; // painted over the grid and under the traces
    sweeps?: boolean; // the x axis is the frequency the device sweeps
    stale: boolean;
    streamId: string;
    label: string;
    markers: MarkerSetting[];
    activeId: string;
    frameXUnit: string;
    limits?: LimitCorner | null; // the drawn frame's worst limit margin for the readout corner, null when none
    measurement?: MeasurementHeadline | null; // the drawn frame's measurement headline for the readout corner, null when none
    onDown: (id: string) => void;
    onMove: (id: string, x: number) => void;
    onKey: (action: NonNullable<KeyAction>) => void;
    onMenu: (event: MouseEvent, x: number | null, hit: string, resetZoom: (() => void) | undefined) => void;
    onRange: (range: Range) => void;
    onFit: () => void;
    onAutoRange: () => void;
    onResetRange: () => void;
    onScale?: (plot: uPlot) => void;
    register?: (plot: uPlot | null) => void;
  } = $props();

  // The readout corner: every marker of the stream, one aligned line each.
  const corner = $derived(cornerRows(unit.readouts, frameXUnit, activeId, pointSpacing(unit.xs)));

  let container = $state<HTMLDivElement | null>(null);
  // The uPlot instance and the key it was built with (units, level axis and colour scheme): any change rebuilds it.
  let plot: uPlot | null = null;
  let plotKey = "";
  let plotXUnit = "";
  // The data's x extent the plot was last fitted to. A change of it (a span or centre write) refits and drops the zoom;
  // between two such changes a drag-zoomed window survives the frames that follow.
  let fittedX: [number, number] | null = null;
  let dragId = "";
  let downClientX = 0;
  let dragged = false;
  let observer: ResizeObserver | null = null;
  // The fixed y range the plot's range function reads; null while Autoscale is on.
  let fixed: Range | null = null;
  // The drag-zoomed window in the frame's x unit and the plot area's left edge, null while the whole sweep shows.
  let zoom = $state.raw<{ min: number; max: number; left: number } | null>(null);
  let badgesShown = $state(false);

  /** The shown y range with the plot area's place, for the axis handle. */
  function shownRange(): (Range & { top: number; height: number }) | null {
    const { min, max } = plot?.scales.y ?? {};
    return plot === null || min === undefined || max === undefined ? null : { min, max, top: plot.over.offsetTop, height: plot.over.clientHeight };
  }

  onMount(() => {
    observer = new ResizeObserver(() => {
      const el = container;
      if (el !== null && plot !== null) {
        plot.setSize({ width: el.clientWidth, height: el.clientHeight });
      }
    });
    if (container !== null) {
      observer.observe(container);
    }
    return () => {
      observer?.disconnect();
      plot?.destroy();
      plot = null;
      plotKey = "";
      register?.(null);
    };
  });

  $effect(() => {
    const el = container;
    const current = unit;
    if (el === null) {
      return;
    }
    plotXUnit = current.data.xUnit;
    const key = [
      current.key,
      axisScale(current.data.x, current.data.xUnit).unit,
      ...current.data.series.map((series) => `${series.id}:${series.unit}:${series.color ?? ""}:${series.stroke ?? ""}`),
      current.axis === null ? "auto" : "fixed",
      scheme,
    ].join("|");
    fixed = current.axis;
    const xs = current.data.x;
    const extent: [number, number] = [xs[0], xs[xs.length - 1]];
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      zoom = null;
      plotKey = key;
      plot = new uPlot(plotOptions(current, el.clientWidth, el.clientHeight), uPlotData(current), el);
      register?.(plot);
      fittedX = extent;
    } else if (fittedX === null || fittedX[0] !== extent[0] || fittedX[1] !== extent[1]) {
      // The data's window changed: refit both scales, so the zoom on the old window goes with it.
      fittedX = extent;
      plot.setData(uPlotData(current));
    } else {
      const min = plot.scales.x.min;
      const max = plot.scales.x.max;
      if (min === undefined || max === undefined || (min === extent[0] && max === extent[1])) {
        plot.setData(uPlotData(current));
      } else {
        // The drag zoom: the new data draws once at the window the user chose (setScale commits the redraw).
        plot.setData(uPlotData(current), false);
        plot.setScale("x", { min, max });
      }
    }
    if (fixed !== null && (plot.scales.y.min !== fixed.min || plot.scales.y.max !== fixed.max)) {
      plot.setScale("y", fixed);
    }
    // The x scale snaps to the data extent (uPlot pads only y), so these are the window the axis shows.
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    // The markers' drawn points in canvas pixels, for the specs that drag a marker to it.
    const drawn = plot;
    el.dataset.markerPos = unit.markers.map((marker) => `${marker.id}:${Math.round(drawn.valToPos(marker.x, "x", true))},${Math.round(drawn.valToPos(marker.y, "y", true))}`).join(";");
    el.dataset.memory = current.memoryNames.map((memory) => memory.slot).join(",");
    el.dataset.series = String(current.data.series.length);
    el.dataset.xUnit = axisScale(current.data.x, current.data.xUnit).unit; // the x axis label and its ticks' prefix
    el.dataset.yUnit = current.data.series[0]?.unit ?? ""; // the y axis label the plot shows, for the tests
  });

  // A new underlay repaints; the traces' paths stay.
  $effect(() => {
    if (underlay !== undefined) {
      plot?.redraw(false);
    }
  });

  /**
   * Reads one colour from the CSS custom properties of the current scheme (src/styles.css), so the plot follows the
   * scheme; a property that is not set falls back to `fallback`.
   *
   * @param name the custom property to read
   * @param fallback the colour to use when the property is unset
   *
   * @return the colour
   */
  function plotColor(name: string, fallback: string): string {
    const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return value === "" ? fallback : value;
  }

  /**
   * The uPlot options of one unit: the x axis with the scaled unit as its label, the y axis with the channel unit and,
   * when the level axis holds one, the fixed display range, and one series per channel in its colour slot. The grid,
   * axis and trace colours come from the CSS custom properties of the current scheme.
   *
   * @param current the plot unit
   * @param width the container width in CSS pixels
   * @param height the container height in CSS pixels
   *
   * @return the uPlot options
   */
  function plotOptions(current: PlotUnit, width: number, height: number): uPlot.Options {
    const data = current.data;
    const scales: uPlot.Scales = { x: { time: false } };
    if (current.logX === true) {
      // The data's own window shows as whole decades, so the axis holds while the ends move; a drag zoom keeps its own.
      scales.x = {
        time: false,
        distr: 3,
        range: (u, min, max) => {
          const xs = u.data[0] as ArrayLike<number>;
          const whole = min === xs[0] && max === xs[xs.length - 1];
          return whole ? [10 ** Math.floor(Math.log10(min)), 10 ** Math.ceil(Math.log10(max))] : [min, max];
        },
      };
    }
    if (current.axis !== null) {
      scales.y = { range: (_u, min, max) => (fixed === null ? [min, max] : [fixed.min, fixed.max]) };
    }
    const grid = plotColor("--uplot-grid", "#c9ccd2");
    const axis_color = plotColor("--uplot-axis", "#5a6068");
    // a time axis reads in ms or µs by its span; the values stay in s
    const time = axisScale(data.x, data.xUnit);
    const x_ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] =>
      tickTexts(splits.map((value) => value / time.factor), step / time.factor);
    const decades = (_u: uPlot, splits: number[]): string[] =>
      splits.map((value) => {
        if (value === null || Math.abs(Math.log10(value) % 1) > 1e-9) {
          return "";
        }
        const shown = formatSI(value, data.xUnit);
        return `${shown.mantissa} ${shown.unit}`;
      });
    const ticks = (_u: uPlot, splits: number[], _axis: number, _space: number, step: number): string[] => tickTexts(splits, step);
    const hooks: uPlot.Hooks.Arrays = {
      drawAxes: [(u) => underlay?.draw(u, plotXUnit)],
      draw: [drawArt, drawLimits, drawMarkers, drawClip],
      // The window attributes and the zoom buttons follow the zoom; the split plots share the x scale.
      setScale: [(u, key) => {
        if (key === "x") {
          if (container !== null) {
            container.dataset.xMin = String(u.scales.x.min ?? "");
            container.dataset.xMax = String(u.scales.x.max ?? "");
          }
          zoom = zoomOf(u);
          onScale?.(u);
        }
      }],
    };
    return {
      width,
      height,
      // uPlot's x scale is a time scale by default; a spectrum's x axis is a frequency, not a timestamp.
      scales,
      // A double click keeps the zoom: the plot's button ends it.
      cursor: { bind: { dblclick: () => () => null } },
      // The y axis and the right edge have fixed sizes, so a waterfall tile above or below lines up with the plot area.
      padding: [8, current.logX === true ? 4 * plot_padding_right : plot_padding_right, 0, 0], // room for the last decade's label
      // The provenance line below the plot carries the settings; the legend would only repeat the channel ids.
      legend: { show: false },
      hooks,
      series: [
        {},
        ...data.series.map((series, index) => ({
          label: series.id,
          stroke: series.stroke ?? plotColor(`--uplot-trace-${series.color ?? (index % 6) + 1}`, "#0057b8"),
          width: 1,
          ...(series.dashed === true ? { dash: [4, 4] } : {}),
        })),
      ],
      axes: [
        { label: current.logX === true ? "Offset from the carrier" : time.unit, values: current.logX === true ? decades : x_ticks, grid: { stroke: grid }, ticks: { stroke: axis_color }, stroke: axis_color },
        { label: data.series[0]?.unit ?? "", values: ticks, size: plot_axis_size, labelSize: plot_label_size, grid: { stroke: grid }, ticks: { stroke: axis_color }, stroke: axis_color },
      ],
    };
  }

  /** The window a drag zoomed to, or null while the plot shows its whole data. */
  function zoomOf(u: uPlot): { min: number; max: number; left: number } | null {
    const xs = u.data[0] as ArrayLike<number>;
    const { min, max } = u.scales.x;
    const slack = 1e-9 * (xs[xs.length - 1] - xs[0]);
    if (min === undefined || max === undefined || (min <= xs[0] + slack && max >= xs[xs.length - 1] - slack)) {
      return null;
    }
    return { min: frameX(min, plotXUnit), max: frameX(max, plotXUnit), left: u.over.offsetLeft };
  }

  function resetZoom(): void {
    const xs = unit.data.x;
    plot?.setScale("x", { min: xs[0], max: xs[xs.length - 1] });
  }

  /** The failing parts of the drawn limit lines, over the lines themselves. */
  function drawLimits(u: uPlot): void {
    const failed = unit.data.series.filter((series) => series.failing !== undefined);
    if (container !== null) {
      container.dataset.failing = failed.map((series) => series.id).join(",");
    }
    const ctx = u.ctx;
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    for (const series of failed) {
      const at = (index: number): [number, number] => [u.valToPos(unit.data.x[index], "x", true), u.valToPos(series.values[index], "y", true)];
      drawFailing(ctx, at, failingPoints(unit.data.x, series.values, series.failing!), window.devicePixelRatio || 1);
    }
    ctx.restore();
  }

  /**
   * Paints the measurement's geometry beside the trace: the channel bands as shaded spans of the plot area, the OBW and
   * gate edges as vertical lines, the burst threshold and the AM envelope's Vmax/Vmin as horizontal lines, and the
   * harmonic, IM3, peak and burst-edge positions as labelled diamonds.
   *
   * @param u the plot
   */
  function drawArt(u: uPlot): void {
    const art = unit.art;
    if (art === undefined || art === null) {
      return;
    }
    const ctx = u.ctx;
    const ratio = window.devicePixelRatio || 1;
    ctx.save();
    const trace = plotColor("--uplot-trace-1", "#0057b8");
    ctx.globalAlpha = 0.12;
    ctx.fillStyle = trace;
    for (const band of art.bands) {
      const from = u.valToPos(band.from, "x", true);
      const to = u.valToPos(band.to, "x", true);
      if (!Number.isFinite(from) || !Number.isFinite(to)) {
        continue;
      }
      ctx.fillRect(Math.min(from, to), u.bbox.top, Math.abs(to - from), u.bbox.height);
    }
    ctx.globalAlpha = 1;
    ctx.strokeStyle = plotColor("--uplot-axis", "#5a6068");
    ctx.lineWidth = ratio;
    for (const line of art.lines) {
      const x = u.valToPos(line.x, "x", true);
      if (!Number.isFinite(x)) {
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(x, u.bbox.top);
      ctx.lineTo(x, u.bbox.top + u.bbox.height);
      ctx.stroke();
    }
    for (const hline of art.hlines ?? []) {
      const y = u.valToPos(hline.y, "y", true);
      if (!Number.isFinite(y)) {
        continue;
      }
      ctx.beginPath();
      if (hline.dashed === true) {
        ctx.setLineDash([4 * ratio, 4 * ratio]);
      }
      ctx.moveTo(u.bbox.left, y);
      ctx.lineTo(u.bbox.left + u.bbox.width, y);
      ctx.stroke();
      ctx.setLineDash([]);
    }
    ctx.strokeStyle = plotColor("--uplot-trace-2", "#c2410c");
    ctx.lineWidth = 2 * ratio;
    // A line past the plot's edge is cut at it.
    ctx.save();
    ctx.beginPath();
    ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
    ctx.clip();
    for (const segment of art.segments ?? []) {
      const from = u.valToPos(segment.from, "x", true);
      const to = u.valToPos(segment.to, "x", true);
      const y = u.valToPos(segment.y, "y", true);
      const end = u.valToPos(segment.y2 ?? segment.y, "y", true);
      if (![from, to, y, end].every(Number.isFinite)) {
        continue;
      }
      ctx.beginPath();
      ctx.setLineDash(segment.dashed === true ? [6 * ratio, 4 * ratio] : []);
      ctx.moveTo(from, y);
      ctx.lineTo(to, end);
      ctx.stroke();
      if (segment.label !== undefined) {
        ctx.font = `${11 * ratio}px sans-serif`;
        ctx.textAlign = "right";
        ctx.fillStyle = plotColor("--text", "#1b1f24");
        ctx.fillText(segment.label, Math.min(to, u.bbox.left + u.bbox.width) - 2 * ratio, end + 13 * ratio);
      }
    }
    ctx.restore();
    ctx.font = `${11 * ratio}px sans-serif`;
    ctx.textAlign = "center";
    ctx.lineJoin = "round";
    ctx.lineWidth = 3 * ratio;
    for (const mark of art.marks) {
      const x = u.valToPos(mark.x, "x", true);
      const y = u.valToPos(mark.y, "y", true);
      if (!Number.isFinite(x) || !Number.isFinite(y)) {
        continue;
      }
      const size = 3.5 * ratio;
      ctx.beginPath();
      ctx.moveTo(x, y - size);
      ctx.lineTo(x + size, y);
      ctx.lineTo(x, y + size);
      ctx.lineTo(x - size, y);
      ctx.closePath();
      ctx.fillStyle = trace;
      ctx.fill();
      // The name sits above the diamond in the text colour on a halo of the plot's background, so the trace line does not cross it.
      ctx.strokeStyle = plotColor("--bg", "#ffffff");
      ctx.strokeText(mark.label, x, y - 6 * ratio - size);
      ctx.fillStyle = plotColor("--text", "#1b1f24");
      ctx.fillText(mark.label, x, y - 6 * ratio - size);
    }
    ctx.restore();
  }

  /**
   * Paints the layer-2 markers: a small triangle above each marker's point and its name; an N dB down marker is a bar
   * between its two crossings, named at its right end.
   *
   * @param u the plot
   */
  function drawMarkers(u: uPlot): void {
    const ctx = u.ctx;
    const ratio = window.devicePixelRatio || 1;
    ctx.save();
    ctx.fillStyle = plotColor("--text", "#1b1f24");
    ctx.font = `${11 * ratio}px sans-serif`;
    ctx.textAlign = "center";
    ctx.textBaseline = "alphabetic"; // the names stand clear above their triangles
    // The name of each drawn memory ends at its line's last point, inside the plot.
    ctx.textAlign = "right";
    for (const name of unit.memoryNames) {
      const cx = u.valToPos(name.x, "x", true);
      const cy = u.valToPos(name.y, "y", true);
      if (Number.isFinite(cx) && Number.isFinite(cy)) {
        ctx.fillText(name.slot, cx, cy - 4 * ratio);
      }
    }
    ctx.textAlign = "center";
    for (const marker of unit.markers) {
      const cx = u.valToPos(marker.x, "x", true);
      const cy = u.valToPos(marker.y, "y", true);
      if (!Number.isFinite(cx) || !Number.isFinite(cy)) {
        continue;
      }
      const size = 5 * ratio;
      if (marker.left !== undefined && marker.right !== undefined) {
        const left = u.valToPos(marker.left, "x", true);
        const right = u.valToPos(marker.right, "x", true);
        ctx.fillRect(left, cy - ratio, Math.max(right - left, ratio), 2 * ratio);
        ctx.fillRect(left - ratio, cy - size, 2 * ratio, 2 * size);
        ctx.fillRect(right - ratio, cy - size, 2 * ratio, 2 * size);
        ctx.textAlign = "left";
        ctx.fillText(marker.id, right + 2 * size, cy + 4 * ratio);
        ctx.textAlign = "center";
        continue;
      }
      ctx.beginPath();
      ctx.moveTo(cx, cy - 2 * ratio);
      ctx.lineTo(cx - size, cy - 2 * ratio - 1.6 * size);
      ctx.lineTo(cx + size, cy - 2 * ratio - 1.6 * size);
      ctx.closePath();
      ctx.fill();
      ctx.fillText(marker.id, cx, cy - 6 * ratio - 1.6 * size);
      // A noise marker carries its density under the point.
      if (marker.noise !== undefined) {
        ctx.fillText(levelText(marker.noise, `${marker.unit ?? ""}/Hz`), cx, cy + 12 * ratio);
      }
    }
    ctx.restore();
  }

  /** The sign of data outside the y axis; the sides stand in `data-clip`. */
  function drawClip(u: uPlot): void {
    if (container !== null) {
      container.dataset.clip = drawClipSigns(u, plotColor("--text", "#1b1f24"));
      container.dataset.yMin = String(u.scales.y.min ?? "");
      container.dataset.yMax = String(u.scales.y.max ?? "");
    }
  }

  /**
   * The data array uPlot takes: the x values first, then one array per channel.
   *
   * @param current the plot unit
   *
   * @return the aligned data
   */
  function uPlotData(current: PlotUnit): uPlot.AlignedData {
    // uPlot skips null only: a NaN at the start of a series would make its autoscaled range NaN.
    return [current.data.x, ...current.data.series.map((series) => (series.values.includes(NaN) ? Array.from(series.values, (value) => (Number.isNaN(value) ? null : value)) : series.values))];
  }

  /** The frame's x value under a pointer event, in the frame's x unit, or null outside the plot area. */
  function frameXAt(event: MouseEvent): number | null {
    if (plot === null) {
      return null;
    }
    const rect = plot.root.getBoundingClientRect();
    const value = plot.posToVal(event.clientX - rect.left - plot.bbox.left, "x");
    return Number.isFinite(value) ? frameX(value, plotXUnit) : null;
  }

  /**
   * The id of the drawn marker the pointer is on: within 8 px of it in x, at any height — on a noisy trace the point
   * jumps with every sweep. Of markers at one x the one nearest in y wins.
   *
   * @param event the pointer event
   *
   * @return the marker's id, or "" for none
   */
  function markerAt(event: MouseEvent): string {
    if (plot === null || unit.markers.length === 0) {
      return "";
    }
    const rect = plot.root.getBoundingClientRect();
    // Both sides in the plot area's own coordinates: the pointer relative to the canvas, the markers' through
    // valToPos without the plot area's offset.
    const px = event.clientX - rect.left - plot.bbox.left;
    const py = event.clientY - rect.top - plot.bbox.top;
    let best = "";
    let bestDx = 8;
    let bestDy = Infinity;
    for (const marker of unit.markers) {
      const mx = plot.valToPos(marker.x, "x", false);
      const my = plot.valToPos(marker.y, "y", false);
      if (!Number.isFinite(mx) || !Number.isFinite(my)) {
        continue;
      }
      const dx = Math.abs(mx - px);
      const dy = Math.abs(my - py);
      if (dx < bestDx || (dx === bestDx && dy < bestDy)) {
        bestDx = dx;
        bestDy = dy;
        best = marker.id;
      }
    }
    return best;
  }

  /** A right click or the context-menu key. */
  function onContextMenu(event: MouseEvent): void {
    onMenu(event, frameXAt(event), markerAt(event), zoom === null ? undefined : resetZoom);
  }

  function onPointerDown(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    downClientX = event.clientX;
    dragged = false;
    dragId = markerAt(event);
    // A drag that starts on a marker moves the marker: uPlot's drag zoom stays off for the gesture, because its moves
    // read drag.x live, and the next pointer down decides it again.
    if (plot !== null && plot.cursor.drag !== undefined) {
      plot.cursor.drag.x = dragId === "";
    }
    if (dragId !== "") {
      onDown(dragId);
      if (container !== null) {
        container.style.cursor = "grabbing";
      }
    }
  }

  function onPointerMove(event: PointerEvent): void {
    if (Math.abs(event.clientX - downClientX) > 3) {
      dragged = true;
    }
    if (dragId !== "") {
      if (dragged) {
        const x = frameXAt(event);
        if (x !== null) {
          onMove(dragId, x);
        }
      }
      return;
    }
    // The cursor shows a marker under the pointer is draggable.
    if (container !== null) {
      container.style.cursor = markerAt(event) === "" ? "" : "grab";
    }
  }

  function onPointerUp(): void {
    dragId = "";
    if (container !== null) {
      container.style.cursor = "";
    }
  }

  function onKeyDown(event: KeyboardEvent): void {
    if (unit.xs.length === 0) {
      return;
    }
    const activeReadout = unit.readouts.find((readout) => readout.id === activeId);
    const context: KeyContext = {
      markers,
      activeId,
      activeX: activeReadout !== undefined && activeReadout.found ? (activeReadout.x ?? null) : null,
      step: unit.xs.length > 1 ? unit.xs[1] - unit.xs[0] : 0,
      window: unit.xs[unit.xs.length - 1] - unit.xs[0],
      centre: (unit.xs[0] + unit.xs[unit.xs.length - 1]) / 2,
    };
    const action = keyAction(event.key, event.shiftKey, context);
    if (action === null) {
      return;
    }
    event.preventDefault();
    onKey(action);
  }
</script>

<div class="plot-wrap">
  <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
  <div
    bind:this={container}
    class="plot-canvas"
    data-stream={streamId}
    data-stale={stale ? "true" : "false"}
    role="application"
    aria-label={unit.logX === true ? `${label} plot` : `${label} plot; the arrow keys move the marker`}
    tabindex="0"
    title={unit.logX === true ? undefined : key_help}
    onpointerdown={onPointerDown}
    onpointermove={onPointerMove}
    onpointerup={onPointerUp}
    onpointerleave={() => (dragId = "")}
    onkeydown={onKeyDown}
    oncontextmenu={onContextMenu}
  ></div>
  <AxisControl
    name={unit.trace === undefined ? "Level" : `T${unit.trace} level`}
    unit={unit.data.series[0]?.unit ?? ""}
    read={shownRange}
    onSet={onRange}
    {onFit}
    onAuto={onAutoRange}
    onReset={onResetRange}
  />
  <!-- The overload and input badges sit past the y axis, in the plot's top-left corner. -->
  <PlotBadges {session} streamId={streamId} left="84px" onVisible={(visible) => (badgesShown = visible)} />
  {#if zoom !== null}
    <ZoomButtons {session} window={zoom} canSweep={sweeps && frameXUnit === "Hz"} left={zoom.left} low={badgesShown} onReset={resetZoom} />
  {/if}
  <ReadoutCorner rows={corner} limits={limits} measurement={measurement} />
</div>

<style>
  .plot-wrap {
    position: relative;
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
  }
  .plot-canvas {
    width: 100%;
    /* The spectrum plot is the centre of the device view: it fills the space the layout leaves it. */
    flex: 1;
    min-height: 0;
    min-width: 0;
  }
  .plot-canvas[data-stale="true"] {
    opacity: 0.35;
  }
</style>
