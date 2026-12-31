<script lang="ts">
  import { getContext, onMount } from "svelte";
  import ColorScale from "./ColorScale.svelte";
  import PlotBadges from "./PlotBadges.svelte";
  import PlotMenu from "./PlotMenu.svelte";
  import { axisSetting, holdRange, withAxis, type Range } from "./lib/axis";
  import { formatQuantity, levelText, pointSpacing, readoutText, windowText } from "./lib/format";
  import { latestFrames } from "./lib/latest";
  import { axisValues, isStale, levelAxis, stableLevelAxis, plot_axis_size, plot_label_size, plot_padding_right } from "./lib/plot";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import type { TileExports } from "./tile_ops";
  import type { ViewPicture } from "./lib/picture";
  import { aspectOf, image_axes, imagePicture } from "./lib/picture_plot";
  import { colorLevels, traceCorrections } from "./lib/spectral2d";
  import { measureOf } from "./lib/measure.svelte";
  import { palettes } from "./lib/waterfall";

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

  const tileId = getContext<string>("tileId");
  const corrections = $derived(traceCorrections(session.schema as SchemaJson, stream, (id) => measureOf(session).of(id)));
  const offset = $derived(corrections.offset); // the image holds the device's levels, what is shown stands this above
  const moved = (range: Range | null, by: number): Range | null => (range === null ? null : { min: range.min + by, max: range.max + by });
  const palette = $derived(typeof settings.palette === "string" && settings.palette in palettes ? settings.palette : "turbo");
  let frame = $state.raw<DecodedFrame | null>(null);
  let canvas = $state<HTMLCanvasElement | null>(null);
  let menu = $state<PlotMenu | null>(null);
  let hover = $state<{ x: number; y: number; flipX: boolean; flipY: boolean; text: string } | null>(null);
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  const image = $derived.by(() => {
    const current = frame;
    const levels = current?.channels[0]?.values;
    if (current === null || current.header.y === null || levels === undefined) {
      return null;
    }
    const xs = axisValues(current.header.x);
    const times = axisValues(current.header.y);
    return { levels, xs, times, unit: current.channels[0].unit, xUnit: current.header.x.unit ?? "", complete: current.header.complete !== false };
  });
  const stale = $derived(isStale(frame?.header.settings_sequence ?? 0, session.lastWriteSequence));
  const manual = $derived(image === null ? null : axisSetting(settings, "colour", image.unit));

  function fit(shown: NonNullable<typeof image>): Range | null {
    return moved(stableLevelAxis({ x: Float64Array.from(shown.xs), xUnit: shown.xUnit, series: [{ id: stream.id, unit: shown.unit, values: Float64Array.from(shown.levels) }] }), offset);
  }

  // The user's range, else the device's level axis, else the first sweep's, held.
  const range = $derived.by((): Range | null => {
    const shown = image;
    if (shown === null) {
      return null;
    }
    if (manual === "auto") {
      return fit(shown);
    }
    const window = `${shown.unit}:${shown.xs[0]}:${shown.xs[shown.xs.length - 1]}:${shown.xs.length}`;
    return manual ?? moved(levelAxis(session.values, session.schema as SchemaJson), offset) ?? holdRange(`${tileId}:colour`, `${window}:${offset}`, shown.complete, () => fit(shown));
  });

  $effect(() => {
    const shown = image;
    const scale = range;
    const ctx = canvas?.getContext("2d");
    if (canvas === null || ctx == null || shown === null || scale === null) {
      return;
    }
    canvas.width = shown.xs.length;
    canvas.height = shown.times.length;
    const pixels = ctx.createImageData(canvas.width, canvas.height);
    colorLevels(shown.levels as Float32Array, canvas.width, new Uint32Array(pixels.data.buffer), moved(scale, -offset)!, palettes[palette]);
    ctx.putImageData(pixels, 0, 0);
    canvas.dataset.rows = String(shown.times.length);
  });

  const age = (row: number): string => formatQuantity(Math.abs(image?.times[row] ?? 0), "s", 4);

  function onMove(event: PointerEvent): void {
    const shown = image;
    const box = (event.currentTarget as HTMLElement).getBoundingClientRect();
    if (shown === null || box.width === 0 || box.height === 0) {
      return;
    }
    const px = event.clientX - box.left;
    const py = event.clientY - box.top;
    const column = Math.min(shown.xs.length - 1, Math.max(0, Math.floor((px / box.width) * shown.xs.length)));
    const row = Math.min(shown.times.length - 1, Math.max(0, Math.floor((py / box.height) * shown.times.length)));
    const level = shown.levels[row * shown.xs.length + column] + offset;
    hover = { x: px, y: py, flipX: px * 2 > box.width, flipY: py * 2 > box.height, text: `${readoutText(shown.xs[column], shown.xUnit, pointSpacing(shown.xs))} · ${age(row)} ago · ${levelText(level, shown.unit)}` };
  }

  function picture(): ViewPicture | null {
    const shown = image;
    const scale = range;
    const source = canvas;
    if (frame === null || shown === null || scale === null || source === null) {
      return null;
    }
    const half = (shown.xs[1] - shown.xs[0]) / 2 || 0;
    const rows = { image: source, from: shown.xs[0] - half, to: shown.xs[shown.xs.length - 1] + half, xUnit: shown.xUnit, ages: shown.times.map((time) => Math.abs(time)) };
    return {
      subject: "",
      frame,
      stream,
      parts: [{ caption: stream.label || stream.id, aspect: aspectOf(source, image_axes), draw: (width, height) => imagePicture(rows, { width, height }), bar: { ...scale, unit: shown.unit, palette } }],
      traces: [],
      markers: [],
      facts: [],
    };
  }
  const tile = getContext<TileExports | undefined>("exports");
  onMount(() => tile?.tools({ menu: () => [], picture }));

  function setRange(next: Range | null): void {
    onSettings({ ranges: withAxis(settings, "colour", next, image?.unit ?? "") });
  }

  function onContextMenu(event: MouseEvent): void {
    const extra = [
      { label: "Fit colour scale once", run: () => setRange(image === null ? null : fit(image)) },
      { label: "Reset colour scale", run: () => setRange(null) },
    ];
    void menu?.open(event, { x: null, hit: "", frame, markable: false, extra });
  }
</script>

<div class="spectrogram" data-stale={stale ? "true" : "false"} style:--left="{plot_axis_size + plot_label_size}px" style:--right="{plot_padding_right}px">
  <p class="caption">{stream.label || stream.id}{#if corrections.transducers}<span class="note">without transducers</span>{/if}</p>
  <div class="body">
    <div class="times">
      {#if image !== null}
        <span>0 s</span>
        <span>−{age(Math.floor((image.times.length - 1) / 2))}</span>
        <span>−{age(image.times.length - 1)}</span>
      {/if}
    </div>
    <!-- svelte-ignore a11y_no_noninteractive_tabindex -->
    <div class="canvas-box" role="group" aria-label="Spectrogram" tabindex="0" oncontextmenu={onContextMenu} onpointermove={onMove} onpointerleave={() => (hover = null)}>
      <canvas bind:this={canvas} data-spectrogram={stream.id}></canvas>
      <PlotBadges {session} streamId={stream.id} />
      {#if hover !== null}
        <div class="readout" class:flipx={hover.flipX} class:flipy={hover.flipY} data-testid="spectrogram-cursor" style:left="{hover.x}px" style:top="{hover.y}px">{hover.text}</div>
      {/if}
    </div>
  </div>
  <div class="axis">
    {#if image !== null}
      <span>{windowText(image.xs[0], image.xUnit, image.xs[image.xs.length - 1] - image.xs[0])}</span><span>{windowText(image.xs[image.xs.length - 1], image.xUnit, image.xs[image.xs.length - 1] - image.xs[0])}</span>
    {/if}
  </div>
  <ColorScale {range} unit={image?.unit ?? ""} manual={manual !== null} {palette} onRange={setRange} onPalette={(next) => onSettings({ palette: next })} />
  <PlotMenu bind:this={menu} {session} streamId={stream.id} />
</div>

<style>
  .spectrogram {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .spectrogram[data-stale="true"] canvas {
    opacity: 0.35;
  }
  .caption {
    margin: 0;
    font-weight: 600;
    color: var(--text);
  }
  .note {
    margin-left: 0.8rem;
    font-weight: normal;
    color: var(--text-dim);
  }
  .body {
    flex: 1;
    min-height: 0;
    display: flex;
    margin-right: var(--right);
  }
  .times {
    width: var(--left);
    flex: none;
    display: flex;
    flex-direction: column;
    justify-content: space-between;
    align-items: flex-end;
    box-sizing: border-box;
    padding-right: 0.3rem;
  }
  .canvas-box {
    flex: 1;
    min-width: 0;
    position: relative;
    outline: 1px solid var(--uplot-axis);
  }
  canvas {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    image-rendering: pixelated;
  }
  .axis {
    display: flex;
    justify-content: space-between;
    margin-left: var(--left);
    margin-right: var(--right);
    flex: none;
  }
  .readout {
    position: absolute;
    z-index: 4;
    transform: translate(10px, 12px);
    padding: 0.1rem 0.4rem;
    background: color-mix(in srgb, var(--surface) 88%, transparent);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    color: var(--text);
    white-space: nowrap;
    pointer-events: none;
  }
  .flipx {
    transform: translate(calc(-100% - 10px), 12px);
  }
  .flipy {
    transform: translate(10px, calc(-100% - 12px));
  }
  .flipx.flipy {
    transform: translate(calc(-100% - 10px), calc(-100% - 12px));
  }
</style>
