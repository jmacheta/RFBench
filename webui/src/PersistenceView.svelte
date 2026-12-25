<script lang="ts">
  import { onMount } from "svelte";
  import TraceView from "./TraceView.svelte";
  import ColorScale from "./ColorScale.svelte";
  import { axisSetting, withAxis, type Range } from "./lib/axis";
  import { latestFrames } from "./lib/latest";
  import { plotX } from "./lib/measure";
  import { axisValues } from "./lib/plot";
  import type { JsonValue, SchemaJson, SchemaStream } from "./lib/panel";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { baseNumber } from "./lib/traces";
  import { channelLabel } from "./lib/views";
  import { colorHits, hitRange, traceStreamFor, type Underlay } from "./lib/spectral2d";
  import { palettes } from "./lib/waterfall";

  // The persistence view: the trace view of the stream's spectrum, with the hit density of the stream painted under the
  // traces as a colour map; the traces keep their markers, axis controls and menu.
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
  const traces = $derived(traceStreamFor(schema, stream));
  const palette = $derived(typeof settings.palette === "string" && settings.palette in palettes ? settings.palette : "turbo");
  const manual = $derived(axisSetting(settings, "colour", "hits"));

  let frame = $state.raw<DecodedFrame | null>(null);
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  // The scale the data gives, held while the window stays.
  let held: { window: string; range: Range } | null = null;
  const image = $derived.by(() => {
    const current = frame;
    const hits = current?.channels[0]?.values;
    if (current === null || current.header.y === null || hits === undefined) {
      return null;
    }
    const xs = axisValues(current.header.x);
    const ys = axisValues(current.header.y);
    const window = [xs[0], xs[xs.length - 1], xs.length, ys[0], ys[ys.length - 1], ys.length].join(":");
    held = { window, range: hitRange(hits, held?.window === window ? held.range : null) };
    return { hits, xs, ys, range: held.range };
  });
  const range = $derived(manual !== null && manual !== "auto" ? manual : (image?.range ?? null));

  // The bitmap as a canvas of one pixel a cell, which the plot stretches over its window.
  const canvas = document.createElement("canvas");
  const underlay = $derived.by((): Underlay | undefined => {
    const shown = image;
    const scale = range;
    const ctx = canvas.getContext("2d");
    if (shown === null || scale === null || ctx === null || shown.xs.length < 2 || shown.ys.length < 2) {
      return undefined;
    }
    const { xs, ys } = shown;
    canvas.width = xs.length;
    canvas.height = ys.length;
    const pixels = ctx.createImageData(xs.length, ys.length);
    colorHits(shown.hits, new Uint32Array(pixels.data.buffer), scale, palettes[palette]);
    ctx.putImageData(pixels, 0, 0);
    // A cell is centred on its frequency and level; the first row is the top one.
    const halfX = (xs[1] - xs[0]) / 2;
    const halfY = (ys[0] - ys[1]) / 2;
    const low = Math.min(ys[0], ys[ys.length - 1]);
    const high = Math.max(ys[0], ys[ys.length - 1]);
    return {
      axis: { min: low, max: high },
      bar: { ...scale, unit: "Hits", palette, log: true },
      draw: (u, xUnit) => {
        const left = u.valToPos(plotX(xs[0] - halfX, xUnit), "x", true);
        const right = u.valToPos(plotX(xs[xs.length - 1] + halfX, xUnit), "x", true);
        const top = u.valToPos(ys[0] + halfY, "y", true);
        const bottom = u.valToPos(ys[ys.length - 1] - halfY, "y", true);
        u.ctx.save();
        u.ctx.beginPath();
        u.ctx.rect(u.bbox.left, u.bbox.top, u.bbox.width, u.bbox.height);
        u.ctx.clip();
        u.ctx.imageSmoothingEnabled = false;
        u.ctx.drawImage(canvas, left, top, right - left, bottom - top);
        u.ctx.restore();
        u.root.dataset.heatmap = `${xs.length}x${ys.length}`;
      },
    };
  });

  /** The traces drawn over the image with what each one holds, in their plot colours. */
  const legend = $derived(
    (traces?.channels ?? []).map((channel) => {
      const parameter = (schema.parameters ?? []).find((candidate) => candidate.tag === "spectrum.trace_mode" && candidate.id === `${channel}.mode`);
      const value = parameter === undefined ? undefined : session.values[parameter.id];
      const mode = parameter?.choices?.find((choice) => choice.id === value)?.label;
      return { channel, color: baseNumber(channel, traces?.channels ?? []), text: mode === undefined ? channelLabel(stream, channel) : `${channelLabel(stream, channel)} ${mode}` };
    }),
  );
</script>

<div class="persistence">
  <p class="legend">
    {#each legend as entry (entry.channel)}
      <span><span class="swatch" style:background="var(--uplot-trace-{entry.color})"></span>{entry.text}</span>
    {/each}
  </p>
  {#if traces === undefined}
    <p>No data</p>
  {:else}
    <TraceView {session} stream={traces} {settings} {onSettings} {scheme} {underlay} />
  {/if}
  <ColorScale
    {range}
    unit="hits (log)"
    manual={manual !== null}
    {palette}
    onRange={(next) => onSettings({ ranges: withAxis(settings, "colour", next, "hits") })}
    onPalette={(next) => onSettings({ palette: next })}
  />
</div>

<style>
  .persistence {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
  }
  .legend {
    display: flex;
    flex-wrap: wrap;
    gap: 0 0.8rem;
    margin: 0;
    font-size: 0.8em;
    color: var(--text-dim);
  }
  .swatch {
    display: inline-block;
    width: 0.8rem;
    height: 0.2rem;
    margin-right: 0.25rem;
    vertical-align: middle;
  }
</style>
