<script lang="ts">
  import { onMount } from "svelte";
  import { frameToPlotData, isStale, levelAxis, stableLevelAxis, type PlotData } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import PlotBadges from "./PlotBadges.svelte";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import { formatQuantity } from "./lib/format";
  import {
    colorRow,
    palettes,
    palette_labels,
    paletteCss,
    plot_axis_size,
    plot_label_size,
    plot_padding_right,
    resampleMax,
    rows_limits,
    waterfallSettings,
    windowKey,
  } from "./lib/waterfall";

  // The waterfall view of doc/webui.md#workspace: a spectrogram of a trace stream, drawn from the frames of its own
  // subscription to the session; the display settings belong to the tile.
  let {
    session,
    stream,
    settings,
    onSettings,
  }: {
    session: DeviceSession;
    stream: SchemaStream;
    settings: Record<string, JsonValue>;
    onSettings: (patch: Record<string, JsonValue>) => void;
  } = $props();

  const display = $derived(waterfallSettings(settings));
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let box = $state<HTMLDivElement | null>(null);
  let context: CanvasRenderingContext2D | null = null;
  let rowImage: ImageData | null = null;
  let rowPixels = new Uint32Array(0);
  let levels = new Float64Array(0);
  let lastDrawn: DecodedFrame | null = null;
  let drawnCanvas: HTMLCanvasElement | null = null;
  let windowId = "";
  let rows = 0;
  let clears = 0;
  let observer: ResizeObserver | null = null;
  // The stable fallback axis of a device without the level tags: the first frame's range per x window, as in the trace.
  let fallbackAxis: { min: number; max: number } | null = null;
  let fallbackKey = "";
  let open = $state(false);
  // The scale of the newest row and the x window, for the colour bar and the axis labels.
  let barMin = $state(0);
  let barMax = $state(0);
  let xLeft = $state("");
  let xRight = $state("");

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const deviceLevel = $derived(levelAxis(session.values, schema));

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    observer = new ResizeObserver(() => layout());
    if (box !== null) {
      observer.observe(box);
    }
    return () => {
      off();
      observer?.disconnect();
    };
  });

  $effect(() => {
    const current = frame;
    const shown = display;
    const level = deviceLevel;
    if (canvas === null || current === null) {
      return;
    }
    const data = frameToPlotData(current);
    if (data === null || data.series.length === 0) {
      return;
    }
    draw(data, current, shown, level);
  });

  /**
   * Sizes the canvas: one canvas pixel per device pixel across, one canvas row per waterfall row; a change clears it.
   */
  function layout(): void {
    const el = canvas;
    const holder = box;
    if (el === null || holder === null) {
      return;
    }
    const pixels = Math.max(1, Math.round(holder.clientWidth * window.devicePixelRatio));
    if (el.width !== pixels || el.height !== display.rows) {
      el.width = pixels;
      el.height = display.rows;
      context = el.getContext("2d");
      rowImage = new ImageData(pixels, 1);
      rowPixels = new Uint32Array(rowImage.data.buffer);
      levels = new Float64Array(pixels);
      rows = 0;
      lastDrawn = null;
    }
  }

  /**
   * Draws the frame as the newest row: the history moves down one row by copying the canvas onto itself, the row is
   * resampled to the canvas width and coloured by the scale, and written at the top. A changed x window clears first.
   *
   * @param data the plot data of the frame
   * @param current the frame the data comes from
   * @param shown the display settings
   * @param level the device's level axis, or null
   */
  function draw(data: PlotData, current: DecodedFrame, shown: ReturnType<typeof waterfallSettings>, level: { min: number; max: number } | null): void {
    const el = canvas;
    if (el === null) {
      return;
    }
    if (el !== drawnCanvas) {
      drawnCanvas = el;
      windowId = "";
      lastDrawn = null;
    }
    layout();
    const ctx = context;
    if (ctx === null || rowImage === null || lastDrawn === current) {
      return;
    }
    const counter = perf("waterfall");
    const begin = counter === null ? 0 : performance.now();
    lastDrawn = current;
    const key = windowKey(data.xUnit, data.x);
    if (key !== windowId) {
      windowId = key;
      ctx.clearRect(0, 0, el.width, el.height);
      rows = 0;
      el.dataset.clears = String(++clears);
      xLeft = formatQuantity(data.x[0], data.xUnit);
      xRight = formatQuantity(data.x[data.x.length - 1], data.xUnit);
    }
    if (level === null && key !== fallbackKey) {
      fallbackKey = key;
      fallbackAxis = stableLevelAxis(data);
    }
    const scale = shown.follow ? (level ?? fallbackAxis ?? { min: shown.floor, max: shown.ceiling }) : { min: shown.floor, max: shown.ceiling };
    resampleMax(data.series[0].values, levels);
    colorRow(levels, rowPixels, scale.min, scale.max, palettes[shown.palette]);
    ctx.drawImage(el, 0, 0, el.width, el.height - 1, 0, 1, el.width, el.height - 1);
    ctx.putImageData(rowImage, 0, 0);
    el.dataset.rows = String(Math.min(++rows, el.height));
    if (scale.min !== barMin || scale.max !== barMax) {
      barMin = scale.min;
      barMax = scale.max;
    }
    perfDone(counter, begin);
  }

  /** Reads a number field and passes it on; a field that is not a number is ignored. */
  function numberField(name: string, text: string): void {
    const value = Number(text);
    if (text.trim() !== "" && Number.isFinite(value)) {
      onSettings({ [name]: value });
    }
  }
</script>

<div class="waterfall" data-stale={stale ? "true" : "false"} style:--left="{plot_axis_size + plot_label_size}px" style:--right="{plot_padding_right}px">
  <div class="caption">
    <span>{stream.label === undefined || stream.label === "" ? stream.id : stream.label}</span>
    <button class="display-button" aria-expanded={open} onclick={() => (open = !open)}>Display</button>
  </div>
  {#if open}
    <div class="popup" role="group" aria-label="Waterfall display settings">
      <label class="check">
        <input type="checkbox" checked={display.follow} onchange={(event) => onSettings({ follow: event.currentTarget.checked })} />
        Follow level axis
      </label>
      <label>
        Floor
        <input type="number" value={display.floor} disabled={display.follow} onchange={(event) => numberField("floor", event.currentTarget.value)} />
      </label>
      <label>
        Ceiling
        <input type="number" value={display.ceiling} disabled={display.follow} onchange={(event) => numberField("ceiling", event.currentTarget.value)} />
      </label>
      <label>
        Palette
        <select value={display.palette} onchange={(event) => onSettings({ palette: event.currentTarget.value })}>
          {#each Object.keys(palettes) as id (id)}
            <option value={id}>{palette_labels[id]}</option>
          {/each}
        </select>
      </label>
      <label>
        Rows
        <input type="number" min={rows_limits.min} max={rows_limits.max} value={display.rows} onchange={(event) => numberField("rows", event.currentTarget.value)} />
      </label>
    </div>
  {/if}
  <div class="canvas-box" bind:this={box}>
    <canvas bind:this={canvas} data-waterfall={stream.id}></canvas>
    <!-- The overload and input badges sit in the canvas box's top-left corner (doc/webui.md#screens). -->
    <PlotBadges {session} streamId={stream.id} />
  </div>
  <div class="axis"><span>{xLeft}</span><span>{xRight}</span></div>
  <div class="bar">
    <span>{+barMin.toFixed(1)}</span>
    <span class="ramp" style:background={paletteCss(display.palette)}></span>
    <span>{+barMax.toFixed(1)} {frame?.channels[0]?.unit ?? ""}</span>
  </div>
</div>

<style>
  .waterfall {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    position: relative;
    font-size: 0.75em;
    color: var(--text-dim);
  }
  .waterfall[data-stale="true"] .canvas-box {
    opacity: 0.35;
  }
  .caption {
    display: flex;
    align-items: center;
    justify-content: space-between;
    font-size: 1.1em;
    font-weight: 600;
    color: var(--text);
    flex: none;
  }
  .display-button {
    font-size: 0.85em;
    padding: 0.05rem 0.5rem;
  }
  .popup {
    position: absolute;
    right: 0;
    top: 1.6rem;
    z-index: 5;
    display: flex;
    flex-direction: column;
    gap: 0.3rem;
    background: var(--surface-2);
    border: 1px solid var(--accent);
    border-radius: var(--radius);
    padding: 0.4rem;
    min-width: 12rem;
    color: var(--text);
  }
  .popup label {
    display: flex;
    justify-content: space-between;
    align-items: center;
    gap: 0.5rem;
  }
  .popup input[type="number"] {
    width: 6rem;
  }
  .canvas-box {
    flex: 1;
    min-height: 0;
    margin-left: var(--left);
    margin-right: var(--right);
    outline: 1px solid var(--uplot-axis);
    position: relative;
  }
  .canvas-box canvas {
    display: block;
    width: 100%;
    height: 100%;
  }
  .axis {
    display: flex;
    justify-content: space-between;
    margin-left: var(--left);
    margin-right: var(--right);
    flex: none;
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 0.4rem;
    margin-left: var(--left);
    margin-right: var(--right);
    flex: none;
  }
  .ramp {
    flex: 1;
    height: 0.5rem;
  }
</style>
