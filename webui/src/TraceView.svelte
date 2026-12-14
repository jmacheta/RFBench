<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { axisValues, channelValues, frameToPlotData, isStale, levelAxis, plotProvenance, stableLevelAxis, type PlotData } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { frameX, mayWrite, measureOfFrame, placeMarker, plotLevel, plotX, sameAxis, writableParameter, type MemoryNote } from "./lib/measure";
  import { measureOf } from "./lib/measure.svelte";
  import { keyAction, key_help, type KeyContext } from "./lib/keys";
  import { formatQuantity } from "./lib/format";
  import TraceReadout from "./TraceReadout.svelte";
  import { plot_axis_size, plot_label_size, plot_padding_right } from "./lib/waterfall";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";

  // The trace view of doc/webui.md#workspace: one line per channel of a trace stream; the session gives the frames, the
  // schema and the values it reads the level axis from.
  let {
    session,
    stream,
    settings,
    onSettings,
    scheme,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
    scheme: "light" | "dark";
  } = $props();
  const schema = $derived(session.schema as SchemaJson);
  const values = $derived(session.values);
  const lastWriteSequence = $derived(session.lastWriteSequence);
  const showProvenance = $derived(session.detailsOpen);

  /** The last frame of this stream; the plot shows it until the next one arrives. */
  let frame = $state<DecodedFrame | null>(null);
  // The newest frame not drawn yet; the plot redraws at most once per animation frame with it only (doc/webui.md).
  let pending: DecodedFrame | null = null;
  let scheduled = 0; // the requestAnimationFrame that draws `pending`, 0 when none is scheduled
  let container = $state<HTMLDivElement | null>(null);
  // The uPlot instance and the key it was built with (units and level axis): either one changes rebuilds it.
  let plot: uPlot | null = null;
  let plotKey = "";
  // The layer-2 markers of the drawn frame on the plot's axes; the draw hook paints them (doc/webui.md#layer-2).
  let markerPoints: { id: string; x: number; y: number; left?: number; right?: number; noise?: number; unit?: string }[] = [];
  let observer: ResizeObserver | null = null;
  // The "Autoscale" checkbox of doc/webui.md#screens, kept in the tile's settings, off by default: the level axis stays fixed.
  const autoscale = $derived(settings.autoscale === true);
  // The stable fallback axis of a device without the level tags (doc/webui.md#screens, P5s1): the first frame's range
  // in the current x window, rounded out to 10 dB; it is kept until Autoscale is on or the window changes.
  let fallbackAxis = $state<{ min: number; max: number } | null>(null);
  let fallbackKey = "";

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  // The fixed y range from the device's display values, or the fallback axis; null when Autoscale is on or a math is applied.
  const deviceLevel = $derived(levelAxis(values, schema));
  // The shown memories named in the provenance line, and the names the plot paints on their lines.
  let memoryNotes = $state<MemoryNote[]>([]);
  let memoryNames: { slot: string; x: number; y: number }[] = [];

  // The layer-2 markers of this stream and the plot interaction (doc/webui.md#layer-2): a click places the active
  // marker, a drag moves it, the keyboard moves it; the plot's x unit for the click's value.
  const measure = $derived(measureOf(session));
  const streamId = $derived(stream.id);
  let plotXUnit = "";
  let dragId = "";
  let downClientX = 0;
  let dragged = false;

  /** The frame's x value under a pointer event, in the frame's x unit, or null outside the plot area. */
  function frameXAt(event: PointerEvent): number | null {
    if (plot === null) {
      return null;
    }
    const rect = plot.root.getBoundingClientRect();
    const value = plot.posToVal(event.clientX - rect.left - plot.bbox.left, "x");
    return Number.isFinite(value) ? frameX(value, plotXUnit) : null;
  }

  /** The x values of the shown frame, in its x unit. */
  function frameXs(): number[] {
    return frame === null ? [] : axisValues(frame.header.x);
  }

  /** The id of the marker whose readout x lies within one point of the pointer's, or "" for none. */
  function markerAt(event: PointerEvent): string {
    const xs = frameXs();
    const readouts = measureOfFrame(frame)?.markers ?? [];
    const x = frameXAt(event);
    if (x === null || xs.length < 2 || readouts.length === 0) {
      return "";
    }
    const spacing = (xs[xs.length - 1] - xs[0]) / (xs.length - 1);
    let best = "";
    let bestDistance = spacing;
    for (const readout of readouts) {
      if (!readout.found || readout.x === undefined) {
        continue;
      }
      const distance = Math.abs(readout.x - x);
      if (distance <= bestDistance) {
        bestDistance = distance;
        best = readout.id;
      }
    }
    return best;
  }

  function onPointerDown(event: PointerEvent): void {
    downClientX = event.clientX;
    dragged = false;
    dragId = markerAt(event);
    if (dragId !== "") {
      measure.pick(streamId, dragId);
    }
  }

  function onPointerMove(event: PointerEvent): void {
    if (Math.abs(event.clientX - downClientX) > 3) {
      dragged = true;
    }
    if (dragId === "" || !dragged) {
      return;
    }
    const x = frameXAt(event);
    if (x !== null) {
      void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, dragId, x) });
    }
  }

  function onPointerUp(event: PointerEvent): void {
    if (!dragged) {
      const x = frameXAt(event);
      if (x !== null) {
        const id = dragId !== "" ? dragId : measure.active(streamId);
        void measure.update(streamId, { markers: placeMarker(measure.of(streamId).markers, id, x) });
      }
    }
    dragId = "";
  }

  /** Writes the active marker's x to the centre parameter, when the schema has a writable one, the axis is in Hz and this client controls. */
  async function writeToCenter(x: number): Promise<void> {
    const parameter = writableParameter(schema, "spectrum.center");
    if (frame?.header.x.unit !== "Hz" || !mayWrite(parameter, session.hasControl)) {
      return;
    }
    try {
      await session.client.request("device.write", { device: session.deviceId, changes: [[parameter.id, x]] });
    } catch {
      // the card's control button shows the state; a refused write needs no banner here
    }
  }

  function onKeyDown(event: KeyboardEvent): void {
    const xs = frameXs();
    if (xs.length === 0) {
      return;
    }
    const readouts = measureOfFrame(frame)?.markers ?? [];
    const activeId = measure.active(streamId);
    const activeReadout = readouts.find((readout) => readout.id === activeId);
    const context: KeyContext = {
      markers: measure.of(streamId).markers,
      activeId,
      activeX: activeReadout !== undefined && activeReadout.found ? (activeReadout.x ?? null) : null,
      step: xs.length > 1 ? (xs[1] - xs[0]) : 0,
      window: xs[xs.length - 1] - xs[0],
      centre: (xs[0] + xs[xs.length - 1]) / 2,
    };
    const action = keyAction(event.key, event.shiftKey, context);
    if (action === null) {
      return;
    }
    event.preventDefault();
    if (action.type === "markers") {
      void measure.update(streamId, { markers: action.markers });
    } else {
      void writeToCenter(action.x);
    }
  }

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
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
      off();
      observer?.disconnect();
      plot?.destroy();
      plot = null;
      plotKey = "";
    };
  });

  $effect(() => {
    const el = container;
    const current = frame;
    if (el === null || current === null) {
      return;
    }
    // The plot mark counts the effect runs that reach the data (the plot's update rate) and times them (doc/webui.md).
    const counter = perf("plot");
    const begin = counter === null ? 0 : performance.now();
    const data = frameToPlotData(current);
    if (data === null) {
      return;
    }
    plotXUnit = data.xUnit;
    // The shown memories drawn beside the live trace (doc/webui.md#layer-2): a dashed line per memory whose x axis equals
    // the frame's; none under an applied math, whose result the plot scales to instead.
    const header = measureOfFrame(current);
    const applied = header?.memory_math != null && header.memory_math.reason === "";
    const drawn: { slot: string; frame: DecodedFrame }[] = [];
    if (!applied) {
      for (const slot of measure.shownSlots(streamId)) {
        const file = measure.fileOf(streamId, slot);
        if (file !== undefined && sameAxis(file.header.x, current.header.x)) {
          drawn.push({ slot, frame: file });
        }
      }
    }
    memoryNotes = drawn.map(({ slot, frame: file }) => ({ slot, frame: file }));
    // A device without the level tags keeps a stable axis: its first frame's range, taken once per x window
    // (doc/webui.md#screens, P5s1); Autoscale releases the axis, a window change re-takes it. The memory lines are not
    // part of the frame's range, so they are appended after this.
    if (deviceLevel === null) {
      const windowKey = `${data.xUnit}:${data.x[0]}:${data.x[data.x.length - 1]}`;
      if (windowKey !== fallbackKey) {
        fallbackKey = windowKey;
        fallbackAxis = stableLevelAxis(data);
      }
    }
    for (const memory of drawn) {
      const channel = memory.frame.channels[0];
      if (channel !== undefined) {
        data.series.push({ id: memory.slot, unit: channel.unit, values: channelValues(channel), dashed: true });
      }
    }
    // The axes are built with the plot: a new unit (MHz to GHz, another channel unit), another level axis or another
    // colour scheme rebuilds it, so the plot follows the scheme.
    markerPoints = (header?.markers ?? []).flatMap((readout) => {
      const y = plotLevel(readout.y);
      if (!readout.found || readout.x === undefined || y === null) {
        return [];
      }
      // A marker on a memory is drawn on that memory's line when the memory is drawn (doc/webui.md#layer-2).
      if (readout.trace !== undefined && !drawn.some((memory) => memory.slot === readout.trace)) {
        return [];
      }
      const ends = readout.left !== undefined && readout.right !== undefined ? { left: plotX(readout.left, data.xUnit), right: plotX(readout.right, data.xUnit) } : {};
      return [{ id: readout.id, x: plotX(readout.x, data.xUnit), y, noise: readout.noise, unit: readout.unit, ...ends }];
    });
    memoryNames = drawn.map((memory) => {
      const series = data.series.find((candidate) => candidate.id === memory.slot);
      const last = (series?.values.length ?? 1) - 1;
      return { slot: memory.slot, x: data.x[last] ?? 0, y: series?.values[last] ?? 0 };
    });
    const axis = autoscale || applied ? null : (deviceLevel ?? fallbackAxis);
    const key = [
      data.xUnit,
      ...data.series.map((series) => `${series.id}:${series.unit}`),
      axis === null ? "auto" : `${axis.min},${axis.max}`,
      scheme,
    ].join("|");
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      plotKey = key;
      plot = new uPlot(plotOptions(data, el.clientWidth, el.clientHeight, axis), uPlotData(data), el);
    } else {
      plot.setData(uPlotData(data));
    }
    // The x scale snaps to the data extent (uPlot pads only y), so these are the window the axis shows.
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    el.dataset.memory = drawn.map((memory) => memory.slot).join(",");
    el.dataset.yUnit = data.series[0]?.unit ?? ""; // the y axis label the plot shows, for the tests of doc/webui.md#tests
    perfDone(counter, begin);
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
   * The uPlot options of one stream: the x axis with the scaled unit as its label, the y axis with the channel unit
   * and, when the level axis holds one, the fixed display range, and one series per channel. The grid, axis and trace
   * colours come from the CSS custom properties of the current scheme (doc/plan.md#p5l).
   *
   * @param data the plot data of the frame
   * @param width the container width in CSS pixels
   * @param height the container height in CSS pixels
   * @param axis the fixed y range, or null to scale to the data
   *
   * @return the uPlot options
   */
  function plotOptions(data: PlotData, width: number, height: number, axis: { min: number; max: number } | null): uPlot.Options {
    const scales: uPlot.Scales = { x: { time: false } };
    if (axis !== null) {
      scales.y = { range: [axis.min, axis.max] };
    }
    const grid = plotColor("--uplot-grid", "#c9ccd2");
    const axis_color = plotColor("--uplot-axis", "#5a6068");
    const trace_colors = [1, 2, 3, 4].map((index) => plotColor(`--uplot-trace-${index}`, "#0057b8"));
    return {
      width,
      height,
      // uPlot's x scale is a time scale by default; a spectrum's x axis is a frequency, not a timestamp.
      scales,
      // The y axis and the right edge have fixed sizes, so a waterfall tile above or below lines up with the plot area.
      padding: [8, plot_padding_right, 0, 0],
      // The provenance line below the plot carries the settings; the legend would only repeat the channel ids.
      legend: { show: false },
      hooks: { draw: [drawMarkers] },
      series: [
        {},
        ...data.series.map((series, index) => ({
          label: series.id,
          stroke: trace_colors[index % trace_colors.length],
          width: 1,
          ...(series.dashed === true ? { dash: [4, 4] } : {}),
        })),
      ],
      axes: [
        { label: data.xUnit, grid: { stroke: grid }, ticks: { stroke: axis_color } },
        { label: data.series[0]?.unit ?? "", size: plot_axis_size, labelSize: plot_label_size, grid: { stroke: grid }, ticks: { stroke: axis_color } },
      ],
    };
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
    // The name of each drawn memory at its line's last point (doc/webui.md#layer-2).
    for (const name of memoryNames) {
      const cx = u.valToPos(name.x, "x", true);
      const cy = u.valToPos(name.y, "y", true);
      if (Number.isFinite(cx) && Number.isFinite(cy)) {
        ctx.fillText(name.slot, cx, cy - 4 * ratio);
      }
    }
    for (const marker of markerPoints) {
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
      ctx.fillText(marker.id, cx, cy - 4 * ratio - 1.6 * size);
      // A noise marker carries its density under the point (doc/webui.md#layer-2).
      if (marker.noise !== undefined) {
        ctx.fillText(formatQuantity(marker.noise, `${marker.unit ?? ""}/Hz`, 4), cx, cy + 12 * ratio);
      }
    }
    ctx.restore();
  }

  /**
   * The data array uPlot takes: the x values first, then one array per channel.
   *
   * @param data the plot data of the frame
   *
   * @return the aligned data
   */
  function uPlotData(data: PlotData): uPlot.AlignedData {
    return [data.x, ...data.series.map((series) => series.values)];
  }
</script>

<figure class="plot">
  <figcaption>
    {stream.label === undefined || stream.label === "" ? stream.id : stream.label}
    <label class="autoscale">
      <input type="checkbox" checked={autoscale} onchange={(event) => onSettings({ autoscale: event.currentTarget.checked })} />
      Autoscale
    </label>
  </figcaption>
  <!-- The plot is the widget the arrows and the click go to, the WAI-ARIA application region of the view. -->
  <!-- svelte-ignore a11y_no_noninteractive_tabindex, a11y_no_noninteractive_element_interactions -->
  <div
    bind:this={container}
    class="plot-canvas"
    data-stream={stream.id}
    data-stale={stale ? "true" : "false"}
    role="application"
    aria-label={`${stream.label === undefined || stream.label === "" ? stream.id : stream.label} plot; the arrow keys move the marker`}
    tabindex="0"
    title={key_help}
    onpointerdown={onPointerDown}
    onpointermove={onPointerMove}
    onpointerup={onPointerUp}
    onpointerleave={() => (dragId = "")}
    onkeydown={onKeyDown}
  ></div>
  <TraceReadout {frame} {schema} deviceName={session.deviceName} memories={memoryNotes} />
  <!-- The provenance line lives behind the Details key, closed by default (doc/plan.md#p5l). -->
  {#if showProvenance}
    <p class="provenance">{provenanceText}</p>
  {/if}
</figure>

<style>
  .plot {
    margin: 0;
    display: flex;
    flex-direction: column;
    flex: 1;
    min-height: 0;
  }
  .plot-canvas {
    width: 100%;
    /* The spectrum plot is the centre of the device view (doc/plan.md#p5l): it fills the space the layout leaves it. */
    flex: 1;
    min-height: 0;
  }
  .plot-canvas[data-stale="true"] {
    opacity: 0.35;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
  .autoscale {
    float: right;
    font-weight: normal;
    font-size: 0.85em;
  }
</style>