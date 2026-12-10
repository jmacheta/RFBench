<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { frameToPlotData, isStale, plotProvenance, type PlotData } from "./lib/plot";
  import type { DecodedFrame, ProtocolClient } from "./lib/protocol";
  import type { SchemaJson, SchemaStream } from "./lib/panel";

  let {
    client,
    deviceId,
    stream,
    schema,
    lastWriteSequence,
  }: {
    client: ProtocolClient;
    deviceId: string;
    stream: SchemaStream;
    schema: SchemaJson;
    lastWriteSequence: number;
  } = $props();

  /** The last frame of this stream; the plot shows it until the next one arrives. */
  let frame = $state<DecodedFrame | null>(null);
  let container = $state<HTMLDivElement | null>(null);
  // The uPlot instance and the channel ids it was built with: a changed channel set rebuilds it.
  let plot: uPlot | null = null;
  let plotChannelIds = "";
  let observer: ResizeObserver | null = null;

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));

  onMount(() => {
    const off = client.on("frame", (params) => {
      const event = params as DecodedFrame;
      if (event.header.device === deviceId && event.header.stream === stream.id) {
        frame = event;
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
      observer?.disconnect();
      plot?.destroy();
      plot = null;
      plotChannelIds = "";
    };
  });

  $effect(() => {
    const el = container;
    const current = frame;
    if (el === null || current === null) {
      return;
    }
    const data = frameToPlotData(current);
    if (data === null) {
      return;
    }
    // The axes are built with the plot: a new unit (MHz to GHz, another channel unit) rebuilds it.
    const channelIds = [data.xUnit, ...data.series.map((series) => `${series.id}:${series.unit}`)].join(",");
    if (plot === null || channelIds !== plotChannelIds) {
      plot?.destroy();
      plotChannelIds = channelIds;
      plot = new uPlot(plotOptions(data, el.clientWidth, el.clientHeight), uPlotData(data), el);
    } else {
      plot.setData(uPlotData(data));
    }
    // The x scale snaps to the data extent (uPlot pads only y), so these are the window the axis shows.
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
  });

  /** The line colours of the channels in order; uPlot has no palette of its own and an unset stroke is invisible. */
  const series_colors = ["#0057b8", "#c43e1c", "#1e7d32", "#7a3ea0"];

  /**
   * The uPlot options of one stream: the x axis with the scaled unit as its label, the y axis with the channel unit,
   * and one series per channel.
   *
   * @param data the plot data of the frame
   * @param width the container width in CSS pixels
   * @param height the container height in CSS pixels
   *
   * @return the uPlot options
   */
  function plotOptions(data: PlotData, width: number, height: number): uPlot.Options {
    return {
      width,
      height,
      // uPlot's x scale is a time scale by default; a spectrum's x axis is a frequency, not a timestamp.
      scales: { x: { time: false } },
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
  <figcaption>{stream.label === undefined || stream.label === "" ? stream.id : stream.label}</figcaption>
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
</style>
