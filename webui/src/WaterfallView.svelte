<script lang="ts">
  import { channelLabel } from "./lib/views";
  import { getContext, onMount } from "svelte";
  import { holdRange, outside, shiftRange, zoomRange, type Range } from "./lib/axis";
  import { measureOfFrame } from "./lib/measure";
  import { axisValues, frameToPlotData, isStale, levelAxis, defaultLevelAxis, stableLevelAxis, type PlotSeries } from "./lib/plot";
  import { latestFrames } from "./lib/latest";
  import PlotBadges from "./PlotBadges.svelte";
  import Menu from "./Menu.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import Divider from "./Divider.svelte";
  import { partSizes } from "./lib/layout";
  import { perf, perfDone, type DecodedFrame } from "./lib/protocol";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";
  import type { ViewPicture } from "./lib/picture";
  import { imagePicture } from "./lib/picture_plot";
  import { numberText, parseQuantity, pointSpacing, windowText } from "./lib/format";
  import {
    colorRow,
    cursorCell,
    cursorFrequency,
    cursorText,
    palettes,
    palette_labels,
    paletteCss,
    plot_axis_size,
    plot_label_size,
    plot_padding_right,
    pushRow,
    resampleMax,
    rows_limits,
    waterfall_min_height,
    waterfallSettings,
    windowKey,
    type WaterfallRow,
  } from "./lib/waterfall";

  // The waterfall view: a spectrogram of a trace stream, one waterfall per channel stacked in the tile, drawn from the
  // frames of its own subscription to the session; the display settings and the colour scale belong to the tile.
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

  /** One channel's waterfall: its canvas and the drawing state of its rows. */
  interface CanvasState {
    el: HTMLCanvasElement | null;
    ctx: CanvasRenderingContext2D | null;
    rowImage: ImageData | null;
    rowPixels: Uint32Array;
    levels: Float64Array;
    history: WaterfallRow[]; // the drawn rows, newest first
    lastDrawn: DecodedFrame | null;
    windowId: string;
    clears: number;
  }

  const display = $derived(waterfallSettings(settings));
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let barMenu = $state<ReturnType<typeof Menu> | undefined>(undefined);
  let stack = $state<HTMLDivElement | null>(null);
  let states: CanvasState[] = [];
  let channelIdKey = "";
  let windowId = "";
  let observer: ResizeObserver | null = null;
  const tileId = getContext<string>("tileId");
  // The sides of the colour scale the newest row leaves.
  let clipped = $state({ above: false, below: false });
  let open = $state(false);
  // The scale of the newest row and the x window, for the colour bar and the axis labels, shared by all channels.
  let barMin = $state(0);
  let barMax = $state(0);
  let xLeft = $state("");
  let xRight = $state("");
  // The cursor's readout: the waterfall it stands on and the pointer's position within its canvas, in CSS pixels.
  let hover = $state<{ index: number; x: number; y: number; flipX: boolean; flipY: boolean; text: string } | null>(null);
  // The pointer's last position, so the readout can follow the rows that scroll under it.
  let lastPointer: { index: number; clientX: number; clientY: number } | null = null;

  const plot = $derived(frame === null ? null : frameToPlotData(frame));
  // The stream's channels in the schema, or the newest frame's when the schema names none.
  const channels = $derived(stream.channels ?? plot?.series.map((series) => series.id) ?? []);
  const multi = $derived(channels.length > 1);
  const blockSizes = $derived(partSizes(settings.sizes, channels.length));

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const deviceLevel = $derived(levelAxis(session.values, schema));

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    });
    observer = new ResizeObserver(() => {
      layoutAll();
      updateReadout();
    });
    if (stack !== null) {
      observer.observe(stack);
    }
    return () => {
      off();
      observer?.disconnect();
    };
  });

  // One drawing state per channel, in the channels' order; a channel whose canvas is new or gone starts with a fresh
  // state, so its history never carries over to another canvas. A changed channel list clears the cursor's readout:
  // the pointer's place belongs to another waterfall now.
  $effect(() => {
    const holder = stack;
    const list = channels;
    if (holder === null) {
      return;
    }
    const key = list.join(",");
    if (key !== channelIdKey) {
      channelIdKey = key;
      lastPointer = null;
      hover = null;
    }
    const els = Array.from(holder.querySelectorAll<HTMLCanvasElement>("canvas[data-waterfall]"));
    states = list.map((id, index) => {
      const el = els[index] ?? null;
      const old = states[index];
      if (old !== undefined && old.el === el) {
        return old;
      }
      return { el, ctx: null, rowImage: null, rowPixels: new Uint32Array(0), levels: new Float64Array(0), history: [], lastDrawn: null, windowId: "", clears: 0 };
    });
  });

  $effect(() => {
    const current = frame;
    const shown = display;
    const chain = current === null ? null : (measureOfFrame(current)?.transducers ?? null);
    const data = plot;
    const list = channels;
    if (current === null || data === null || data.series.length === 0 || list.length === 0) {
      updateReadout();
      return;
    }
    layoutAll();
    // the device's level axis is in dBFS: a calibrated trace stands `levelOffset` above it
    const moved = data.series[0].unit === "dBm" ? (session.levelOffset ?? 0) : 0;
    const level = chain === null && deviceLevel !== null ? { min: deviceLevel.min + moved, max: deviceLevel.max + moved } : null;
    const key = windowKey(data.xUnit, data.x);
    if (key !== windowId) {
      windowId = key;
      xLeft = windowText(data.x[0], data.xUnit, data.x[data.x.length - 1] - data.x[0]);
      xRight = windowText(data.x[data.x.length - 1], data.xUnit, data.x[data.x.length - 1] - data.x[0]);
    }
    // Following takes the device's level axis, else the range of the first complete sweep of this window.
    const fallback =
      level !== null ? null : holdRange(`${tileId}:colour`, `${key}:${chain?.revision}:${data.series[0].unit}`, current.header.complete !== false, () => defaultLevelAxis(data));
    // One scale for every channel of the tile.
    const scale = shown.follow ? (level ?? fallback ?? { min: shown.floor, max: shown.ceiling }) : { min: shown.floor, max: shown.ceiling };
    const hits = data.series.map((series) => outside(series.values, scale));
    const nowClipped = { above: hits.some((hit) => hit.above), below: hits.some((hit) => hit.below) };
    if (scale.min !== barMin || scale.max !== barMax) {
      barMin = scale.min;
      barMax = scale.max;
    }
    for (const [index, id] of list.entries()) {
      const series = data.series.find((candidate) => candidate.id === id);
      const state = states[index];
      if (series !== undefined && state !== undefined) {
        drawChannel(state, series, current, shown, scale, key);
      }
    }
    clipped = nowClipped;
    // The rows moved under the pointer: the readout names the row that is under it now.
    updateReadout();
  });

  /**
   * Sizes every canvas: one canvas pixel per device pixel across, one canvas row per waterfall row; a change clears
   * that canvas's history.
   */
  function layoutAll(): void {
    const holder = stack;
    if (holder === null) {
      return;
    }
    const pixels = Math.max(1, Math.round(holder.clientWidth * window.devicePixelRatio));
    for (const state of states) {
      const el = state.el;
      if (el === null) {
        continue;
      }
      // A canvas the sync effect created fresh has no context yet: it takes the sizing branch even when its default
      // size already matches, so it never stays unsized.
      if (el.width !== pixels || el.height !== display.rows || state.ctx === null) {
        el.width = pixels;
        el.height = display.rows;
        state.ctx = el.getContext("2d");
        state.rowImage = new ImageData(pixels, 1);
        state.rowPixels = new Uint32Array(state.rowImage.data.buffer);
        state.levels = new Float64Array(pixels);
        state.history = [];
        state.lastDrawn = null;
      }
    }
  }

  /**
   * Draws the frame's channel as the newest row of its canvas: the history moves down one row by copying the canvas
   * onto itself, the channel is resampled to the canvas width and coloured by the scale, and the row is written at the
   * top with its time, unit and resampled levels recorded for the cursor's readout. A changed x window clears the
   * canvas first.
   *
   * @param state the channel's drawing state
   * @param series the channel's series of the frame
   * @param current the frame the data comes from
   * @param shown the display settings
   * @param scale the level scale every channel of the tile draws with
   * @param key the frame's x window key
   */
  function drawChannel(state: CanvasState, series: PlotSeries, current: DecodedFrame, shown: ReturnType<typeof waterfallSettings>, scale: { min: number; max: number }, key: string): void {
    const el = state.el;
    const ctx = state.ctx;
    if (el === null || ctx === null || state.rowImage === null || state.lastDrawn === current) {
      return;
    }
    const counter = perf("waterfall");
    const begin = counter === null ? 0 : performance.now();
    state.lastDrawn = current;
    if (key !== state.windowId) {
      state.windowId = key;
      ctx.clearRect(0, 0, el.width, el.height);
      state.history = [];
      el.dataset.clears = String(++state.clears);
    }
    resampleMax(series.values, state.levels);
    colorRow(state.levels, state.rowPixels, scale.min, scale.max, palettes[shown.palette]);
    ctx.drawImage(el, 0, 0, el.width, el.height - 1, 0, 1, el.width, el.height - 1);
    ctx.putImageData(state.rowImage, 0, 0);
    // The row keeps the levels the pixels were coloured from, so the readout names the true level outside the scale.
    pushRow(state.history, { time: current.header.time, unit: series.unit, levels: Float32Array.from(state.levels) }, el.height);
    el.dataset.rows = String(state.history.length);
    perfDone(counter, begin);
  }

  /** The waterfalls with their times and the colour scale, for the picture of the tile. */
  function picture(): ViewPicture | null {
    const data = plot;
    if (frame === null || data === null) {
      return null;
    }
    const parts = states.flatMap((state, index) => {
      const el = state.el;
      if (el === null || state.history.length === 0) {
        return [];
      }
      const newest = Date.parse(state.history[0].time);
      const ages = state.history.map((row) => (newest - Date.parse(row.time)) / 1000);
      const rows = { image: el, from: data.x[0], to: data.x[data.x.length - 1], xUnit: data.xUnit, ages };
      const bar = { min: barMin, max: barMax, unit: state.history[0].unit, palette: display.palette };
      return [{ caption: channelLabel(stream, channels[index]), height: multi ? 280 : 400, draw: (width: number, height: number) => imagePicture(rows, { width, height }), bar }];
    });
    const rows = states[0]?.history.length ?? 0;
    return parts.length === 0 ? null : { subject: "", frame, stream, parts, traces: [], markers: [], facts: [{ label: "Rows", value: `${rows} sweeps` }] };
  }
  const tile = getContext<TileExports | undefined>("exports");
  onMount(() => tile?.tools({ menu: () => [], picture }));

  /** The colour scale as the user's own floor and ceiling. */
  function setScale(range: Range): void {
    onSettings({ follow: false, floor: +range.min.toPrecision(6), ceiling: +range.max.toPrecision(6) });
  }

  /** Keeps the range of the sweep on screen as the colour scale. */
  function fitOnce(): void {
    const range = plot === null ? null : stableLevelAxis(plot);
    if (range !== null) {
      setScale(range);
    }
  }

  /** The wheel over the colour bar zooms the scale, a drag moves it. */
  function onBarWheel(event: WheelEvent): void {
    event.preventDefault();
    const box = (event.currentTarget as HTMLElement).getBoundingClientRect();
    setScale(zoomRange({ min: barMin, max: barMax }, event.deltaY > 0 ? 1.25 : 0.8, Math.min(1, Math.max(0, (event.clientX - box.left) / box.width))));
  }

  let barDrag: { x: number; range: Range; width: number } | null = null;

  function onBarDown(event: PointerEvent): void {
    const bar = event.currentTarget as HTMLElement;
    bar.setPointerCapture(event.pointerId);
    barDrag = { x: event.clientX, range: { min: barMin, max: barMax }, width: bar.getBoundingClientRect().width };
  }

  function onBarMove(event: PointerEvent): void {
    if (barDrag !== null && Math.abs(event.clientX - barDrag.x) > 3) {
      setScale(shiftRange(barDrag.range, (barDrag.x - event.clientX) / barDrag.width));
    }
  }

  /** A right click or the context-menu key on the colour bar, the colour axis: its range entries. */
  function onBarMenu(event: MouseEvent): void {
    event.preventDefault();
    void barMenu?.show({ x: event.clientX, y: event.clientY }, [
      { label: "Set colour scale…", run: () => (open = true) },
      { label: "Fit colour scale once", run: fitOnce },
      { label: "Reset colour scale", run: () => onSettings({ follow: true }) },
    ], event.currentTarget as HTMLElement);
  }

  /** A right click on a waterfall: the frequency under the pointer for the window writes. */
  function onContextMenu(event: MouseEvent): void {
    const box = event.target instanceof Element ? event.target.closest<HTMLElement>(".canvas-box") : null;
    const rect = box?.getBoundingClientRect();
    const xs = frame === null ? [] : axisValues(frame.header.x);
    const x = rect === undefined || rect.width === 0 || xs.length < 2 ? null : xs[0] + ((event.clientX - rect.left) / rect.width) * (xs[xs.length - 1] - xs[0]);
    void menu?.open(event, { x, hit: "", frame, markable: false });
  }

  /**
   * The pointer's move over the stack: the pointer's last position is kept, so the readout follows the rows that
   * scroll under it.
   *
   * @param event the pointer event on the stack
   */
  function onCursorMove(event: PointerEvent): void {
    const target = event.target;
    if (!(target instanceof Element)) {
      lastPointer = null;
      hover = null;
      return;
    }
    const box = target.closest<HTMLElement>(".canvas-box");
    const canvas = box === null ? null : box.querySelector<HTMLCanvasElement>("canvas");
    const index = channels.indexOf(canvas?.dataset.channel ?? "");
    if (index < 0) {
      lastPointer = null;
      hover = null;
      return;
    }
    lastPointer = { index, clientX: event.clientX, clientY: event.clientY };
    updateReadout();
  }

  /**
   * The cursor's readout at the pointer's last position: the channel, the frequency of the bin the column's maximum
   * came from, the row's time and the row's own level. Nothing shows where no drawn row is or the column holds no
   * number.
   */
  function updateReadout(): void {
    const data = plot;
    const pointer = lastPointer;
    if (pointer === null || data === null) {
      hover = null;
      return;
    }
    const state = states[pointer.index];
    const el = state?.el ?? null;
    if (state === undefined || el === null || state.history.length === 0) {
      hover = null;
      return;
    }
    const rect = el.getBoundingClientRect();
    const px = pointer.clientX - rect.left;
    const py = pointer.clientY - rect.top;
    const cell = cursorCell(px, py, rect.width, rect.height, el.width, el.height, state.history.length);
    if (cell === null) {
      hover = null;
      return;
    }
    const row = state.history[cell.row];
    const level = row.levels[cell.col];
    if (!Number.isFinite(level)) {
      hover = null;
      return;
    }
    const series = data.series.find((candidate) => candidate.id === channels[pointer.index]);
    if (series === undefined) {
      hover = null;
      return;
    }
    const freq = cursorFrequency(cell.col, el.width, series.values.length, data.x, series.values);
    hover = {
      index: pointer.index,
      x: px,
      y: py,
      flipX: px * 2 > rect.width,
      flipY: py * 2 > rect.height,
      text: cursorText(channelLabel(stream, channels[pointer.index]), freq, data.xUnit, pointSpacing(data.x), row.time, level, row.unit),
    };
  }

  /** Reads a number field and passes it on; a field that is not a number is ignored. */
  function numberField(name: string, text: string): void {
    const parsed = parseQuantity(text, "dB");
    if (parsed.ok) {
      onSettings({ [name]: parsed.value });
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
        <input type="text" inputmode="decimal" data-step="1" value={numberText(display.floor)} disabled={display.follow} onchange={(event) => numberField("floor", event.currentTarget.value)} />
      </label>
      <label>
        Ceiling
        <input type="text" inputmode="decimal" data-step="1" value={numberText(display.ceiling)} disabled={display.follow} onchange={(event) => numberField("ceiling", event.currentTarget.value)} />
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
      <button onclick={fitOnce}>Fit once</button>
    </div>
  {/if}
  <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
  <div
    class="stack"
    class:multi
    role="group"
    bind:this={stack}
    style:--wf-min="{waterfall_min_height}px"
    oncontextmenu={onContextMenu}
    tabindex="0"
    onpointermove={onCursorMove}
    onpointerleave={() => {
      lastPointer = null;
      hover = null;
    }}
  >
    {#each channels as channel, index (channel)}
      {#if index > 0}
        <Divider row={false} sizes={blockSizes} index={index - 1} mins={[waterfall_min_height, waterfall_min_height]} label="Resize the waterfalls" onSizes={(next) => onSettings({ sizes: next })} />
      {/if}
      <div class="wf-block" style:flex="{blockSizes[index]} 1 0">
        {#if multi}
          <div class="wf-label">{channelLabel(stream, channel)}</div>
        {/if}
        <div class="canvas-box">
          <canvas data-waterfall={stream.id} data-channel={channel}></canvas>
          {#if index === 0}
            <!-- The overload and input badges sit in the first canvas box's top-left corner. -->
            <PlotBadges {session} streamId={stream.id} />
          {/if}
          {#if hover !== null && hover.index === index}
            <div
              class="wf-readout"
              class:flipx={hover.flipX}
              class:flipy={hover.flipY}
              data-testid="waterfall-cursor"
              style:left="{hover.x}px"
              style:top="{hover.y}px"
            >
              {hover.text}
            </div>
          {/if}
        </div>
      </div>
    {/each}
  </div>
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
  <Menu bind:this={barMenu} label="Colour scale actions" />
  <div class="axis"><span>{xLeft}</span><span>{xRight}</span></div>
  <div class="bar" data-clip={[clipped.above ? "above" : "", clipped.below ? "below" : ""].join(" ").trim()}>
    <span title={clipped.below ? "Data below the scale" : ""}>{clipped.below ? "◂ " : ""}{numberText(+barMin.toFixed(1))}</span>
    <button type="button" class="ramp" aria-label="Colour scale" title="Click to set the scale, wheel to zoom, drag to move" style:background={paletteCss(display.palette)}
      onclick={() => (open = true)} oncontextmenu={onBarMenu} onwheel={onBarWheel} onpointerdown={onBarDown} onpointermove={onBarMove} onpointerup={() => (barDrag = null)}></button>
    <span title={clipped.above ? "Data above the scale" : ""}>{numberText(+barMax.toFixed(1))} {frame?.channels[0]?.unit ?? ""}{clipped.above ? " ▸" : ""}</span>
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
  .popup input {
    width: 6rem;
  }
  /* The stack of the tile's waterfalls: one per channel, equal heights, scrolling when the tile is too short for all
     of them at the minimum height. */
  .stack {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    margin-left: var(--left);
    margin-right: var(--right);
    overflow-y: auto;
  }
  .stack.multi .wf-block {
    min-height: var(--wf-min);
  }
  .wf-block {
    min-height: 0;
    display: flex;
    flex-direction: column;
  }
  .wf-label {
    flex: none;
    color: var(--text-dim);
    white-space: nowrap;
    overflow: hidden;
    text-overflow: ellipsis;
  }
  .canvas-box {
    flex: 1;
    min-height: 0;
    outline: 1px solid var(--uplot-axis);
    position: relative;
  }
  .canvas-box canvas {
    display: block;
    width: 100%;
    height: 100%;
  }
  /* The cursor's readout, at the pointer and turned aside near the canvas's edges so it stays inside. */
  .wf-readout {
    position: absolute;
    z-index: 4;
    transform: translate(10px, 12px);
    padding: 0.1rem 0.4rem;
    background: color-mix(in srgb, var(--surface) 88%, transparent);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    font-size: 0.78em;
    color: var(--text);
    white-space: nowrap;
    pointer-events: none;
  }
  .wf-readout.flipx {
    transform: translate(calc(-100% - 10px), 12px);
  }
  .wf-readout.flipy {
    transform: translate(10px, calc(-100% - 12px));
  }
  .wf-readout.flipx.flipy {
    transform: translate(calc(-100% - 10px), calc(-100% - 12px));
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
    padding: 0;
    border: none;
    border-radius: 0;
    box-shadow: none;
    cursor: ew-resize;
    touch-action: none;
  }
</style>
