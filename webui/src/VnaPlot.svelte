<script lang="ts">
  import { onMount } from "svelte";
  import uPlot from "uplot";
  import "uplot/dist/uPlot.min.css";
  import { axisValues, isStale, plotProvenance, scaleFrequency } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import { plot_axis_size, plot_label_size, plot_padding_right } from "./lib/waterfall";
  import { formatQuantity } from "./lib/format";
  import type { DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { all_channels, delayRange, groupDelay, magnitudeDb, phaseDeg, roundedRange, shownChannels, unwrapDeg, vswr } from "./lib/vna";

  // The cartesian S-parameter views of doc/webui.md#vna-views: log magnitude, phase, magnitude with phase on a second
  // axis, VSWR and group delay of the tile's channel(s); the format is the view id.
  let {
    session,
    stream,
    settings,
    onSettings,
    scheme,
    view,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
    scheme: "light" | "dark";
    view: string;
  } = $props();

  type Format = "logmag" | "phase" | "magphase" | "vswr" | "delay";
  /** One drawn line: its label, the uPlot scale it is drawn on, its unit and its values. */
  interface Line {
    label: string;
    scale: "y" | "y2";
    unit: string;
    values: Float64Array;
  }

  const format = $derived(view.replace(/^vna_/, "") as Format);
  const channels = $derived(stream.channels ?? []);
  // Magnitude with phase draws one channel on two axes; the other formats may draw every channel.
  const allowAll = $derived(format !== "magphase");
  const shown = $derived(shownChannels(settings, channels, format === "magphase" || format === "delay", allowAll));
  const unwrap = $derived(settings.unwrap === true);
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let container = $state<HTMLDivElement | null>(null);
  let plot: uPlot | null = null;
  let plotKey = "";
  let observer: ResizeObserver | null = null;
  // The ranges the scales take on the next redraw; the range functions of the plot read them.
  let ranges: { y: { min: number; max: number } | null; y2: { min: number; max: number } | null } = { y: null, y2: null };
  let lines: Line[] = [];
  let xValues = new Float64Array(0);
  let xUnit = "";
  let readout = $state("");

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const provenanceText = $derived(frame === null ? "" : plotProvenance(frame.header.provenance, schema));

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    observer = new ResizeObserver(() => {
      if (container !== null && plot !== null) {
        plot.setSize({ width: container.clientWidth, height: container.clientHeight });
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
    const hz = axisValues(current.header.x);
    const scaled = scaleFrequency(hz, current.header.x.unit ?? "");
    xValues = Float64Array.from(scaled.values);
    xUnit = scaled.unit;
    lines = buildLines(current, hz, format, shown, unwrap);
    ranges = rangesOf(lines, format, unwrap);
    const key = [format, xUnit, ...lines.map((line) => `${line.label}:${line.scale}`), scheme].join("|");
    const data: uPlot.AlignedData = [xValues, ...lines.map((line) => Array.from(line.values, (value) => (Number.isFinite(value) ? value : null)))];
    if (plot === null || key !== plotKey) {
      plot?.destroy();
      plotKey = key;
      plot = new uPlot(plotOptions(el.clientWidth, el.clientHeight), data, el);
    } else {
      plot.setData(data);
    }
    el.dataset.xMin = String(plot.scales.x.min ?? "");
    el.dataset.xMax = String(plot.scales.x.max ?? "");
    el.dataset.yMin = String(plot.scales.y.min ?? "");
    el.dataset.yMax = String(plot.scales.y.max ?? "");
    el.dataset.channels = lines.map((line) => line.label).join(",");
  });

  /**
   * The lines of a format: one per shown channel, or for magnitude with phase the magnitude and the phase of one.
   *
   * @param current the frame
   * @param hz the frame's x values in Hz
   * @param shownFormat the format
   * @param ids the channels to draw
   * @param unwrapped whether the phase is unwrapped
   *
   * @return the lines
   */
  function buildLines(current: DecodedFrame, hz: number[], shownFormat: Format, ids: string[], unwrapped: boolean): Line[] {
    const result: Line[] = [];
    for (const id of ids) {
      const channel = current.channels.find((candidate) => candidate.id === id && candidate.complex);
      if (channel === undefined) {
        continue;
      }
      const name = id.toUpperCase();
      const wrapped = shownFormat === "phase" || shownFormat === "magphase" || shownFormat === "delay" ? phaseDeg(channel.values) : null;
      const phase = wrapped === null ? null : unwrapped || shownFormat === "delay" ? unwrapDeg(wrapped) : wrapped;
      if (shownFormat === "logmag" || shownFormat === "magphase") {
        result.push({ label: shownFormat === "magphase" ? `${name} mag` : name, scale: "y", unit: "dB", values: magnitudeDb(channel.values) });
      }
      if ((shownFormat === "phase" || shownFormat === "magphase") && phase !== null) {
        result.push({ label: shownFormat === "magphase" ? `${name} phase` : name, scale: shownFormat === "magphase" ? "y2" : "y", unit: "°", values: phase });
      }
      if (shownFormat === "vswr") {
        result.push({ label: name, scale: "y", unit: "", values: vswr(channel.values) });
      }
      if (shownFormat === "delay" && phase !== null) {
        result.push({ label: name, scale: "y", unit: "ns", values: groupDelay(phase, hz).map((seconds) => seconds * 1e9) });
      }
    }
    return result;
  }

  /**
   * The y ranges of a format, stable from frame to frame: dB in 10 dB steps, a wrapped phase ±180°, an unwrapped one in
   * 90° steps, VSWR from 1 to at most 10, the group delay of the points within 30 dB of the peak.
   *
   * @param drawn the lines
   * @param shownFormat the format
   * @param unwrapped whether the phase is unwrapped
   *
   * @return the range of each scale, null to let uPlot choose
   */
  function rangesOf(drawn: Line[], shownFormat: Format, unwrapped: boolean): typeof ranges {
    const on = (scale: "y" | "y2"): Float64Array[] => drawn.filter((line) => line.scale === scale).map((line) => line.values);
    const phaseRange = (values: Float64Array[]) => (unwrapped ? roundedRange(values, 90) : { min: -180, max: 180 });
    switch (shownFormat) {
      case "logmag":
        return { y: roundedRange(on("y"), 10), y2: null };
      case "magphase":
        return { y: roundedRange(on("y"), 10), y2: phaseRange(on("y2")) };
      case "phase":
        return { y: phaseRange(on("y")), y2: null };
      case "vswr": {
        const top = roundedRange(on("y"), 1)?.max ?? 2;
        return { y: { min: 1, max: Math.min(Math.max(top, 2), 10) }, y2: null };
      }
      case "delay": {
        const magnitudes = shown.map((id) => frame?.channels.find((candidate) => candidate.id === id)).filter((channel) => channel !== undefined);
        let range: { min: number; max: number } | null = null;
        drawn.forEach((line, index) => {
          const own = magnitudes[index] === undefined ? null : delayRange(line.values, magnitudeDb(magnitudes[index].values));
          if (own !== null) {
            range = range === null ? own : { min: Math.min(range.min, own.min), max: Math.max(range.max, own.max) };
          }
        });
        return { y: range, y2: null };
      }
    }
  }

  /** Reads one colour from the CSS custom properties of the current scheme (src/styles.css). */
  function cssColor(name: string, fallback: string): string {
    const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
    return value === "" ? fallback : value;
  }

  /**
   * The uPlot options: the x axis in the scaled frequency unit, the y axis in the format's unit and, for magnitude with
   * phase, the phase on a right axis; the ranges come from `ranges` on every redraw.
   *
   * @param width the container width in CSS pixels
   * @param height the container height in CSS pixels
   *
   * @return the options
   */
  function plotOptions(width: number, height: number): uPlot.Options {
    const grid = cssColor("--uplot-grid", "#c9ccd2");
    const axisColor = cssColor("--uplot-axis", "#5a6068");
    const colors = [1, 2, 3, 4].map((index) => cssColor(`--uplot-trace-${index}`, "#0057b8"));
    const rangeOf = (scale: "y" | "y2") => (_u: uPlot, min: number, max: number): uPlot.Range.MinMax => {
      const fixed = ranges[scale];
      return fixed === null ? [min, max] : [fixed.min, fixed.max];
    };
    const yUnit = lines.find((line) => line.scale === "y")?.unit ?? "";
    const axes: uPlot.Axis[] = [
      { label: xUnit, grid: { stroke: grid }, ticks: { stroke: axisColor } },
      { scale: "y", label: format === "vswr" ? "VSWR" : yUnit, size: plot_axis_size, labelSize: plot_label_size, grid: { stroke: grid }, ticks: { stroke: axisColor } },
    ];
    const scales: uPlot.Scales = { x: { time: false }, y: { range: rangeOf("y") } };
    if (format === "magphase") {
      scales.y2 = { range: rangeOf("y2") };
      axes.push({ scale: "y2", side: 1, label: "°", size: plot_axis_size, labelSize: plot_label_size, grid: { show: false }, ticks: { stroke: axisColor } });
    }
    return {
      width,
      height,
      scales,
      padding: [8, format === "magphase" ? 0 : plot_padding_right, 0, 0],
      legend: { show: false },
      series: [{}, ...lines.map((line, index) => ({ label: line.label, scale: line.scale, stroke: colors[index % colors.length], width: 1 }))],
      axes,
      hooks: { setCursor: [(u: uPlot) => (readout = readoutAt(u.cursor.idx ?? null))] },
    };
  }

  /**
   * The cursor readout: the frequency and every line's value at the point under the cursor.
   *
   * @param index the point index, null when the cursor is outside the plot
   *
   * @return the text, empty outside the plot
   */
  function readoutAt(index: number | null): string {
    if (index === null || index < 0 || index >= xValues.length) {
      return "";
    }
    const parts = lines.map((line) => {
      const value = line.values[index];
      return `${line.label} ${Number.isFinite(value) ? value.toFixed(2) : "∞"}${line.unit === "" ? "" : ` ${line.unit}`}`;
    });
    return [formatQuantity(xValues[index], xUnit, 6), ...parts].join("  ");
  }
</script>

<figure class="plot">
  <figcaption>
    <select aria-label="Channel" value={allowAll && settings.channel === all_channels ? all_channels : (shown[0] ?? "")} onchange={(event) => onSettings({ channel: event.currentTarget.value })}>
      {#each channels as id (id)}
        <option value={id}>{id.toUpperCase()}</option>
      {/each}
      {#if allowAll && channels.length > 1}
        <option value={all_channels}>All</option>
      {/if}
    </select>
    {#if format === "phase" || format === "magphase"}
      <label class="option">
        <input type="checkbox" checked={unwrap} onchange={(event) => onSettings({ unwrap: event.currentTarget.checked })} />
        Unwrap
      </label>
    {/if}
  </figcaption>
  <div bind:this={container} class="plot-canvas" data-vna-view={view} data-stream={stream.id} data-stale={stale ? "true" : "false"}></div>
  <!-- The cursor readout; the marker readout of the measurement layer (doc/plan.md#p6) takes its place beside it. -->
  <p class="readout" data-readout>{readout}</p>
  {#if session.detailsOpen}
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
  figcaption {
    display: flex;
    align-items: center;
    gap: 0.5rem;
    font-size: 0.85em;
  }
  figcaption select {
    padding: 0 0.2rem;
  }
  .option {
    font-weight: normal;
  }
  .plot-canvas {
    width: 100%;
    flex: 1;
    min-height: 0;
  }
  .plot-canvas[data-stale="true"] {
    opacity: 0.35;
  }
  .readout {
    margin: 0;
    min-height: 1.3em;
    font-family: var(--font-readout);
    font-size: 0.8em;
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .provenance {
    font-size: 0.85em;
    overflow-wrap: anywhere;
  }
</style>
