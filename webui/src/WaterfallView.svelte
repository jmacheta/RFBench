<script lang="ts">
  import Popup from "./Popup.svelte";
  import QuantityField from "./QuantityField.svelte";
  import { channelLabel } from "./lib/views";
  import { getContext, onMount } from "svelte";
  import { axisSetting, holdRange, outside, withAxis, shiftRange, zoomRange, type Range } from "./lib/axis";
  import { frameX } from "./lib/readout";
  import { measureOfFrame } from "./lib/measure";
  import { axisValues, frameToPlotData, isStale, levelAxis, defaultLevelAxis, stableLevelAxis, raisedAxis, type PlotSeries, plot_axis_size, plot_label_size, plot_padding_right } from "./lib/plot";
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
  import { aspectOf, image_axes, imagePicture } from "./lib/picture_plot";
  import { isLog, levelText, numberText, parseQuantity, pointSpacing, windowText } from "./lib/format";
  import { colorRow, cursorCell, cursorFrequency, cursorText, palettes, palette_labels, paletteCss, pushRow, resampleMax, rows_limits, waterfall_min_height, waterfallSettings, windowKey, type WaterfallRow } from "./lib/waterfall";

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

  interface CanvasState {
    el: HTMLCanvasElement | null;
    ctx: CanvasRenderingContext2D | null;
    rowImage: ImageData | null;
    rowPixels: Uint32Array;
    levels: Float64Array;
    history: WaterfallRow[]; // newest first
    lastDrawn: string | null; // its time
    windowId: string;
    clears: number;
  }

  const default_scale = { min: -120, max: -20 };
  const display = $derived(waterfallSettings(settings));
  const schema = $derived(session.schema as SchemaJson);

  let frame = $state.raw<DecodedFrame | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let barMenu = $state<ReturnType<typeof Menu> | undefined>(undefined);
  let stack = $state<HTMLDivElement | null>(null);
  let states: CanvasState[] = [];
  let channelIdKey = "";
  let observer: ResizeObserver | null = null;
  const tileId = getContext<string>("tileId");
  let open = $state(false);
  let popup = $state<ReturnType<typeof Popup> | undefined>(undefined);
  type Hover = { index: number; x: number; y: number; flipX: boolean; flipY: boolean; text: string };
  let hover = $state<Hover | null>(null);
  // The readout follows the rows that scroll under it.
  let lastPointer: { index: number; clientX: number; clientY: number } | null = null;

  const plot = $derived(frame === null ? null : frameToPlotData(frame));
  const channels = $derived(stream.channels ?? plot?.series.map((series) => series.id) ?? []);
  const multi = $derived(channels.length > 1);
  const blockSizes = $derived(partSizes(settings.sizes, channels.length));

  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const levelUnit = $derived(frame?.channels[0]?.unit ?? "");
  const deviceLevel = $derived(levelAxis(session.values, schema));

  onMount(() => {
    const off = latestFrames(session, stream.id, (next) => {
      frame = next;
    }, true);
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

  // A new canvas starts with a fresh state, so no history carries over to it.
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

  /** The colour scale of the shown sweep, what lies outside it, and the ends of the axis. */
  const scaled = $derived.by(() => {
    const data = plot;
    if (frame === null || data === null || data.series.length === 0) {
      return null;
    }
    const header = measureOfFrame(frame);
    const chain = header?.transducers ?? null;
    // the device's level axis is in dBFS: a calibrated trace stands `levelOffset` above it
    const offset = header?.level_offset ?? 0;
    const moved = (data.series[0].unit === "dBm" ? (session.levelOffset ?? 0) : 0) + offset;
    const level = chain === null && deviceLevel !== null ? raisedAxis(deviceLevel, moved, data.series[0].unit) : null;
    const key = windowKey(data.xUnit, data.x);
    // Following takes the device's level axis, else the range of the first complete sweep of this window.
    const fallback =
      level !== null ? null : holdRange(`${tileId}:colour`, `${key}:${chain?.revision}:${offset}:${data.series[0].unit}`, frame.header.complete !== false, () => defaultLevelAxis(data));
    const own = axisSetting(settings, "colour", data.series[0].unit);
    const manual = own === "auto" || own === null ? null : own;
    // dB numbers mean nothing to a linear unit
    const fixed = manual ?? (isLog(data.series[0].unit) ? default_scale : (level ?? fallback ?? default_scale));
    const scale = display.follow ? (level ?? fallback ?? fixed) : fixed;
    const hits = data.series.map((series) => outside(series.values, scale));
    const span = data.x[data.x.length - 1] - data.x[0];
    return {
      ...scale,
      fixed,
      above: hits.some((hit) => hit.above),
      below: hits.some((hit) => hit.below),
      key,
      left: windowText(data.x[0], data.xUnit, span),
      right: windowText(data.x[data.x.length - 1], data.xUnit, span),
    };
  });
  const ends = $derived(scaled ?? { min: 0, max: 0, fixed: default_scale, above: false, below: false, left: "", right: "" });

  $effect(() => {
    const current = frame;
    const shown = display;
    const scale = scaled;
    const data = plot;
    const list = channels;
    if (current === null || data === null || scale === null || list.length === 0) {
      updateReadout();
      return;
    }
    layoutAll();
    for (const [index, id] of list.entries()) {
      const series = data.series.find((candidate) => candidate.id === id);
      const state = states[index];
      if (series !== undefined && state !== undefined) {
        drawChannel(state, series, data.x, current, shown, scale, scale.key);
      }
    }
    updateReadout();
  });

  /** One canvas pixel per device pixel across, one canvas row per waterfall row. */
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
      // A fresh canvas has no context yet, even when its default size already matches.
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

  function drawChannel(state: CanvasState, series: PlotSeries, x: Float64Array, current: DecodedFrame, shown: ReturnType<typeof waterfallSettings>, scale: { min: number; max: number }, key: string): void {
    const el = state.el;
    const ctx = state.ctx;
    if (el === null || ctx === null || state.rowImage === null || state.lastDrawn === current.header.time) {
      return;
    }
    const counter = perf("waterfall");
    const begin = counter === null ? 0 : performance.now();
    state.lastDrawn = current.header.time; // the server sends a sweep again after a change of its markers
    if (key !== state.windowId) {
      state.windowId = key;
      ctx.clearRect(0, 0, el.width, el.height);
      state.history = [];
      el.dataset.clears = String(++state.clears);
    }
    resampleMax(series.values, state.levels, current.header.x.points === undefined ? undefined : x);
    colorRow(state.levels, state.rowPixels, scale.min, scale.max, palettes[shown.palette]);
    ctx.drawImage(el, 0, 0, el.width, el.height - 1, 0, 1, el.width, el.height - 1);
    ctx.putImageData(state.rowImage, 0, 0);
    // The readout names the true level outside the scale.
    pushRow(state.history, { time: current.header.time, unit: series.unit, levels: Float32Array.from(state.levels) }, el.height);
    el.dataset.rows = String(state.history.length);
    perfDone(counter, begin);
  }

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
      const scale = { min: ends.min, max: ends.max, unit: state.history[0].unit, palette: display.palette };
      return [{ caption: channelLabel(stream, channels[index]), aspect: aspectOf(el, image_axes), draw: (width: number, height: number) => imagePicture(rows, { width, height }), bar: scale }];
    });
    const rows = states[0]?.history.length ?? 0;
    return parts.length === 0 ? null : { subject: "", frame, stream, parts, traces: [], markers: [], facts: [{ label: "Rows", value: `${rows} sweeps` }] };
  }
  const tile = getContext<TileExports | undefined>("exports");
  onMount(() => tile?.tools({ menu: () => [], picture }));

  const endText = (value: number): string => (isLog(levelUnit) ? numberText(+value.toFixed(1)) : levelText(value, levelUnit));

  function setScale(range: Range): void {
    const next = { min: +range.min.toPrecision(6), max: +range.max.toPrecision(6) };
    onSettings({ follow: false, ranges: withAxis(settings, "colour", next, plot?.series[0]?.unit ?? "") });
  }

  function fitOnce(): void {
    const range = plot === null ? null : stableLevelAxis(plot);
    if (range !== null) {
      setScale(range);
    }
  }

  function onBarWheel(event: WheelEvent): void {
    event.preventDefault();
    const box = (event.currentTarget as HTMLElement).getBoundingClientRect();
    setScale(zoomRange({ min: ends.min, max: ends.max }, event.deltaY > 0 ? 1.25 : 0.8, Math.min(1, Math.max(0, (event.clientX - box.left) / box.width))));
  }

  let barDrag: { x: number; range: Range; width: number; moved: boolean; held: boolean } | null = null;

  function onBarDown(event: PointerEvent): void {
    if (event.button !== 0) {
      return;
    }
    const bar = event.currentTarget as HTMLElement;
    bar.setPointerCapture(event.pointerId);
    barDrag = { x: event.clientX, range: { min: ends.min, max: ends.max }, width: bar.getBoundingClientRect().width, moved: false, held: true };
  }

  function onBarMove(event: PointerEvent): void {
    if (barDrag === null || !barDrag.held) {
      return;
    }
    barDrag.moved ||= Math.abs(event.clientX - barDrag.x) > 3;
    if (barDrag.moved) {
      setScale(shiftRange(barDrag.range, (barDrag.x - event.clientX) / barDrag.width));
    }
  }

  // The click follows the pointerup, so the drag is kept until the next press.
  function onBarUp(): void {
    if (barDrag !== null) {
      barDrag.held = false;
    }
  }

  function onBarClick(event: MouseEvent): void {
    // A drag ends in a click too; detail 0 is the keyboard.
    if (event.detail === 0 || barDrag === null || !barDrag.moved) {
      popup?.open();
    }
    barDrag = null;
  }

  function onBarMenu(event: MouseEvent): void {
    event.preventDefault();
    void barMenu?.show({ x: event.clientX, y: event.clientY }, [
      { label: "Set colour scale…", run: () => popup?.open() },
      { label: "Fit colour scale once", run: fitOnce },
      { label: "Reset colour scale", run: () => onSettings({ follow: true }) },
    ], event.currentTarget as HTMLElement);
  }

  function onContextMenu(event: MouseEvent): void {
    const box = event.target instanceof Element ? event.target.closest<HTMLElement>(".canvas-box") : null;
    const rect = box?.getBoundingClientRect();
    const xs = frame === null ? [] : axisValues(frame.header.x);
    const x = rect === undefined || rect.width === 0 || xs.length < 2 ? null : xs[0] + ((event.clientX - rect.left) / rect.width) * (xs[xs.length - 1] - xs[0]);
    void menu?.open(event, { x, hit: "", frame, markable: false });
  }

  function onCursorMove(event: PointerEvent): void {
    const target = event.target;
    const box = target instanceof Element ? target.closest<HTMLElement>(".canvas-box") : null;
    const canvas = box === null ? null : box.querySelector<HTMLCanvasElement>("canvas");
    const index = channels.indexOf(canvas?.dataset.channel ?? "");
    lastPointer = index < 0 ? null : { index, clientX: event.clientX, clientY: event.clientY };
    updateReadout();
  }

  /** The frequency is of the bin the column's maximum came from. */
  function readoutAt(): Hover | null {
    const data = plot;
    const pointer = lastPointer;
    if (pointer === null || data === null) {
      return null;
    }
    const state = states[pointer.index];
    const el = state?.el ?? null;
    if (state === undefined || el === null || state.history.length === 0) {
      return null;
    }
    const rect = el.getBoundingClientRect();
    const px = pointer.clientX - rect.left;
    const py = pointer.clientY - rect.top;
    const cell = cursorCell(px, py, rect.width, rect.height, el.width, el.height, state.history.length);
    if (cell === null) {
      return null;
    }
    const row = state.history[cell.row];
    const level = row.levels[cell.col];
    if (!Number.isFinite(level)) {
      return null;
    }
    const series = data.series.find((candidate) => candidate.id === channels[pointer.index]);
    if (series === undefined) {
      return null;
    }
    const freq = cursorFrequency(cell.col, el.width, series.values.length, data.x, series.values, frame?.header.x.points !== undefined);
    return {
      index: pointer.index,
      x: px,
      y: py,
      flipX: px * 2 > rect.width,
      flipY: py * 2 > rect.height,
      text: cursorText(channelLabel(stream, channels[pointer.index]), frameX(freq, data.xUnit), frame?.header.x.unit ?? "", frameX(pointSpacing(data.x), data.xUnit), row.time, level, row.unit),
    };
  }

  function updateReadout(): void {
    hover = readoutAt();
  }

  function setRows(text: string): void {
    const parsed = parseQuantity(text, "");
    if (parsed.ok) {
      onSettings({ rows: parsed.value });
    }
  }
</script>

<div class="waterfall" data-stale={stale ? "true" : "false"} style:--left="{plot_axis_size + plot_label_size}px" style:--right="{plot_padding_right}px">
  <div class="caption">
    <span>{stream.label === undefined || stream.label === "" ? stream.id : stream.label}</span>
    <Popup bind:this={popup} label="Waterfall display settings" text="Display" attributes={{ class: "display-button", "aria-expanded": open }} onopen={(shown) => (open = shown)}>
      {#snippet children()}
        <div class="settings">
          <label class="check">
            <input type="checkbox" checked={display.follow} onchange={(event) => onSettings({ follow: event.currentTarget.checked })} />
            Follow level axis
          </label>
          <label>
            Floor
            <QuantityField id="wf-{tileId}-{stream.id}-floor" label="Floor" value={ends.fixed.min} unit={levelUnit} step="1" disabled={display.follow} check={(value) => (value < ends.fixed.max ? "" : "not below the ceiling")} onSet={(min) => setScale({ min, max: ends.fixed.max })} />
          </label>
          <label>
            Ceiling
            <QuantityField id="wf-{tileId}-{stream.id}-ceiling" label="Ceiling" value={ends.fixed.max} unit={levelUnit} step="1" disabled={display.follow} check={(value) => (value > ends.fixed.min ? "" : "not above the floor")} onSet={(max) => setScale({ min: ends.fixed.min, max })} />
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
            <input type="number" min={rows_limits.min} max={rows_limits.max} value={display.rows} onchange={(event) => setRows(event.currentTarget.value)} />
          </label>
          <button onclick={fitOnce}>Fit once</button>
        </div>
      {/snippet}
    </Popup>
  </div>
  <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
  <div
    class="stack"
    class:multi
    role="group"
    aria-label="Waterfall"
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
  <div class="axis"><span>{ends.left}</span><span>{ends.right}</span></div>
  <div class="bar" data-clip={[ends.above ? "above" : "", ends.below ? "below" : ""].join(" ").trim()}>
    <span title={ends.below ? "Data below the scale" : ""}>{ends.below ? "◂ " : ""}{endText(ends.min)}</span>
    <button type="button" class="ramp" aria-label="Colour scale" title="Click: set scale, wheel: zoom, drag: move" style:background={paletteCss(display.palette)}
      onclick={onBarClick} oncontextmenu={onBarMenu} onwheel={onBarWheel} onpointerdown={onBarDown} onpointermove={onBarMove} onpointerup={onBarUp} onpointercancel={onBarUp}></button>
    <span title={ends.above ? "Data above the scale" : ""}>{endText(ends.max)}{isLog(levelUnit) ? ` ${levelUnit}` : ""}{ends.above ? " ▸" : ""}</span>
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
  .caption :global(.display-button) {
    font-size: 0.85em;
    padding: 0.05rem 0.5rem;
  }
  .settings {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
  }
  .settings label {
    display: grid;
    grid-template-columns: 1fr 6rem 3rem;
    align-items: center;
    gap: 0.5rem;
  }
  .settings label.check {
    display: flex;
  }
  .settings label:not(.check) > :global(:is(input, select)) {
    width: 100%;
    min-width: 0;
    box-sizing: border-box;
  }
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
