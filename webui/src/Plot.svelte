<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { frameToPlotData, isStale, levelAxis, plotProvenance, type PlotData } from "./lib/plot";
  import { perf, perfDone, type DecodedFrame, type ProtocolClient } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";

  let {
    client,
    deviceId,
    stream,
    schema,
    lastWriteSequence,
    values,
  }: {
    client: ProtocolClient;
    deviceId: string;
    stream: SchemaStream;
    schema: SchemaJson;
    lastWriteSequence: number;
    values: Record<string, JsonValue>;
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

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));
  // The fixed y range from the device's display values; null when Autoscale is on or the device lacks both tags.
  const level = $derived(autoscale ? null : levelAxis(values, schema));

  onMount(() => {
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
    // The axes are built with the plot: a new unit (MHz to GHz, another channel unit) or another level axis rebuilds it.
    const key = [
      data.xUnit,
      ...data.series.map((series) => `${series.id}:${series.unit}`),
      level === null ? "auto" : `${level.min},${level.max}`,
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
    perfDone(counter, begin);
  });

  /** The line colours of the channels in order; uPlot has no palette of its own and an unset stroke is invisible. */
  const series_colors = ["#0057b8", "#c43e1c", "#1e7d32", "#7a3ea0"];

  /**
   * The uPlot options of one stream: the x axis with the scaled unit as its label, the y axis with the channel unit
   * and, when the level axis holds one, the fixed display range, and one series per channel.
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
          stroke: series_colors[index % series_colors.length],
          width: 1,
        })),
      ],
      axes: [{ label: data.xUnit }, { label: data.series[0]?.unit ?? "" }],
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
  </figcaption>
  <div bind:this={container} class="plot-canvas" data-stream={stream.id} data-stale={stale ? "true" : "false"}></div>
  <p class="provenance">{provenanceText}</p>
</figure>

<style>
  .plot {
    margin: 0;
  }
  .plot-canvas {
    width: 100%;
    height: 240px;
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