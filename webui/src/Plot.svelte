<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { frameToPlotData, isStale, levelAxis, plotProvenance, stableLevelAxis, type PlotData } from "./lib/plot";
  import { colorRow, palette_css, resampleMax, storedWaterfall, storeWaterfall, waterfall_rows, windowKey } from "./lib/waterfall";
  import { perf, perfDone, type DecodedFrame, type ProtocolClient } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";

  let {
    client,
    deviceId,
    stream,
    schema,
    lastWriteSequence,
    values,
    scheme,
    showProvenance,
  }: {
    client: ProtocolClient;
    deviceId: string;
    stream: SchemaStream;
    schema: SchemaJson;
    lastWriteSequence: number;
    values: Record<string, JsonValue>;
    scheme: "light" | "dark";
    showProvenance: boolean;
  } = $props();

  /** The last frame of this stream; the plot shows it until the next one arrives. */
  let frame = $state<DecodedFrame | null>(null);
  // The newest frame not drawn yet; the plot redraws at most once per animation frame with it only (doc/webui.md).
  let pending: DecodedFrame | null = null;
  let scheduled = 0; // the requestAnimationFrame that draws `pending`, 0 when none is scheduled
  let container = $state<HTMLDivElement | null>(null);
  // The uPlot instance and the key it was built with (units and level axis): either one changes rebuilds it.
  let plot: uPlot | null = null;
  let plotKey = "";
  let observer: ResizeObserver | null = null;
  // The "Autoscale" checkbox of doc/webui.md#screens: UI only, off by default, so the level axis stays fixed.
  let autoscale = $state(false);
  // The stable fallback axis of a device without the level tags (doc/webui.md#screens, P5s1): the first frame's range
  // in the current x window, rounded out to 10 dB; it is kept until Autoscale is on or the window changes.
  let fallbackAxis = $state<{ min: number; max: number } | null>(null);
  let fallbackKey = "";

  // The waterfall of doc/webui.md#screens: the switch (kept per device and plot), its canvas, one row buffer and the
  // frame and window it last drew; `levels` and `row` are sized to the canvas width.
  let waterfall = $state(false);
  let waterfallCanvas = $state<HTMLCanvasElement | null>(null);
  let waterfallBox = $state<HTMLDivElement | null>(null);
  let waterfallContext: CanvasRenderingContext2D | null = null;
  let rowImage: ImageData | null = null;
  let rowPixels = new Uint32Array(0);
  let levels = new Float64Array(0);
  let lastDrawn: DecodedFrame | null = null;
  let drawnCanvas: HTMLCanvasElement | null = null;
  let waterfallWindow = "";
  let waterfallRows = 0;
  let waterfallClears = 0;
  // The level labels of the colour bar, the scale of the newest row.
  let barMin = $state(0);
  let barMax = $state(0);

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  // The fixed y range from the device's display values, or the fallback axis; null when Autoscale is on.
  const deviceLevel = $derived(levelAxis(values, schema));
  const level = $derived(autoscale ? null : (deviceLevel ?? fallbackAxis));

  onMount(() => {
    waterfall = storedWaterfall(deviceId, stream.id);
    const off = client.on("frame", (params) => {
      const event = params as DecodedFrame;
      if (event.header.device === deviceId && event.header.stream === stream.id) {
        pending = event; // a faster stream replaces the frame before the next animation frame draws it
        if (scheduled === 0) {
          scheduled = requestAnimationFrame(() => {
            scheduled = 0;
            const next = pending;
            pending = null;
            if (next !== null) {
              frame = next;
            }
          });
        }
      }
    });
    observer = new ResizeObserver(() => {
      const el = container;
      if (el !== null && plot !== null) {
        plot.setSize({ width: el.clientWidth, height: el.clientHeight });
        layoutWaterfall();
      }
    });
    if (container !== null) {
      observer.observe(container);
    }
    return () => {
      off();
      if (scheduled !== 0) {
        cancelAnimationFrame(scheduled);
        scheduled = 0;
      }
      pending = null;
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
    // A device without the level tags keeps a stable axis: its first frame's range, taken once per x window
    // (doc/webui.md#screens, P5s1); Autoscale releases the axis, a window change re-takes it.
    if (deviceLevel === null) {
      const windowKey = `${data.xUnit}:${data.x[0]}:${data.x[data.x.length - 1]}`;
      if (windowKey !== fallbackKey) {
        fallbackKey = windowKey;
        fallbackAxis = stableLevelAxis(data);
      }
    }
    // The axes are built with the plot: a new unit (MHz to GHz, another channel unit), another level axis or another
    // colour scheme rebuilds it, so the plot follows the scheme.
    const key = [
      data.xUnit,
      ...data.series.map((series) => `${series.id}:${series.unit}`),
      level === null ? "auto" : `${level.min},${level.max}`,
      scheme,
    ].join("|");
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      plotKey = key;
      plot = new uPlot(plotOptions(data, el.clientWidth, el.clientHeight, level), uPlotData(data), el);
    } else {
      plot.setData(uPlotData(data));
    }
    // The x scale snaps to the data extent (uPlot pads only y), so these are the window the axis shows.
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    el.dataset.yUnit = data.series[0]?.unit ?? ""; // the y axis label the plot shows, for the tests of doc/webui.md#tests
    perfDone(counter, begin);
    drawWaterfall(data, current, plot);
  });

  /**
   * Puts the waterfall canvas under the plot area: the same left edge and width as uPlot's plot area, one canvas pixel
   * per device pixel across; a change of width clears the canvas.
   */
  function layoutWaterfall(): void {
    const canvas = waterfallCanvas;
    const box = waterfallBox;
    if (canvas === null || box === null || plot === null) {
      return;
    }
    const left = plot.over.offsetLeft;
    const width = plot.over.offsetWidth;
    box.style.marginLeft = `${left}px`;
    box.style.width = `${width}px`;
    const pixels = Math.max(1, Math.round(width * window.devicePixelRatio));
    if (canvas.width !== pixels || canvas.height !== waterfall_rows) {
      canvas.width = pixels;
      canvas.height = waterfall_rows;
      waterfallContext = canvas.getContext("2d");
      rowImage = new ImageData(pixels, 1);
      rowPixels = new Uint32Array(rowImage.data.buffer);
      levels = new Float64Array(pixels);
      waterfallRows = 0;
    }
  }

  /**
   * Draws the frame as the newest waterfall row: the history moves down one row by copying the canvas onto itself, the
   * row is resampled to the canvas width, coloured by the plot's level axis and written at the top. A frame is drawn
   * once, and a changed x window clears the history first.
   *
   * @param data the plot data of the frame
   * @param current the frame the data comes from
   * @param shown the plot, whose y scale is the colour scale
   */
  function drawWaterfall(data: PlotData, current: DecodedFrame, shown: uPlot): void {
    const canvas = waterfallCanvas;
    if (!waterfall || canvas === null || data.series.length === 0) {
      lastDrawn = null;
      drawnCanvas = null;
      return;
    }
    if (canvas !== drawnCanvas) {
      drawnCanvas = canvas; // a new canvas (the switch went on) starts an empty history
      waterfallWindow = "";
      lastDrawn = null;
    }
    layoutWaterfall();
    const ctx = waterfallContext;
    if (ctx === null || rowImage === null || lastDrawn === current) {
      return;
    }
    const counter = perf("waterfall");
    const begin = counter === null ? 0 : performance.now();
    lastDrawn = current;
    const key = windowKey(data.xUnit, data.x);
    if (key !== waterfallWindow) {
      waterfallWindow = key;
      ctx.clearRect(0, 0, canvas.width, canvas.height);
      waterfallRows = 0;
      canvas.dataset.clears = String(++waterfallClears);
    }
    const min = shown.scales.y.min ?? 0;
    const max = shown.scales.y.max ?? 1;
    resampleMax(data.series[0].values, levels);
    colorRow(levels, rowPixels, min, max);
    ctx.drawImage(canvas, 0, 0, canvas.width, canvas.height - 1, 0, 1, canvas.width, canvas.height - 1);
    ctx.putImageData(rowImage, 0, 0);
    canvas.dataset.rows = String(Math.min(++waterfallRows, waterfall_rows));
    if (min !== barMin || max !== barMax) {
      barMin = min;
      barMax = max;
    }
    perfDone(counter, begin);
  }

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
      // The provenance line below the plot carries the settings; the legend would only repeat the channel ids.
      legend: { show: false },
      series: [
        {},
        ...data.series.map((series, index) => ({
          label: series.id,
          stroke: trace_colors[index % trace_colors.length],
          width: 1,
        })),
      ],
      axes: [
        { label: data.xUnit, grid: { stroke: grid }, ticks: { stroke: axis_color } },
        { label: data.series[0]?.unit ?? "", grid: { stroke: grid }, ticks: { stroke: axis_color } },
      ],
    };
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
      <input type="checkbox" checked={autoscale} onchange={(event) => (autoscale = event.currentTarget.checked)} />
      Autoscale
    </label>
    <label class="autoscale">
      <input
        type="checkbox"
        checked={waterfall}
        onchange={(event) => {
          waterfall = event.currentTarget.checked;
          storeWaterfall(deviceId, stream.id, waterfall);
        }}
      />
      Waterfall
    </label>
  </figcaption>
  <div bind:this={container} class="plot-canvas" data-stream={stream.id} data-stale={stale ? "true" : "false"}></div>
  {#if waterfall}
    <!-- Under the plot area, aligned to it by layoutWaterfall; greyed with the plot while its frame is stale. -->
    <div bind:this={waterfallBox} class="waterfall" data-stale={stale ? "true" : "false"}>
      <canvas bind:this={waterfallCanvas} data-waterfall={stream.id}></canvas>
      <div class="bar">
        <span>{+barMin.toFixed(1)}</span>
        <span class="ramp" style:background={palette_css}></span>
        <span>{+barMax.toFixed(1)} {frame?.channels[0]?.unit ?? ""}</span>
      </div>
    </div>
  {/if}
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
  .waterfall {
    flex: none;
    font-size: 0.75em;
    color: var(--text-dim);
  }
  .waterfall[data-stale="true"] {
    opacity: 0.35;
  }
  .waterfall canvas {
    display: block;
    width: 100%;
    height: 9rem;
    border: 1px solid var(--uplot-axis);
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 0.4rem;
  }
  .ramp {
    flex: 1;
    height: 0.5rem;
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