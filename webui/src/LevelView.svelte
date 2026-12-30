<script lang="ts">
  import { pixelRatio } from "./lib/picture_mode";
  import { heldMax } from "./lib/level";
  import { getContext, onMount, untrack } from "svelte";
  import { formatQuantity, levelText } from "./lib/format";
  import { latestFrames } from "./lib/latest";
  import type { JsonValue, SchemaStream } from "./lib/panel";
  import type { ViewPicture } from "./lib/picture";
  import { cssColor, levelAxis, plot_font } from "./lib/plot";
  import type { DecodedFrame } from "./lib/protocol";
  import type { DeviceSession } from "./lib/session.svelte";
  import { channelLabel } from "./lib/views";
  import type { TileExports } from "./tile_ops";

  let { session, stream }: { session: DeviceSession; stream: SchemaStream } = $props();

  let frame = $state.raw<DecodedFrame | null>(null);
  let highest = $state.raw<Record<string, number>>({});
  let at = "";

  const tuned = $derived((session.schema?.parameters ?? []).find((parameter) => parameter.tag === "receiver.frequency"));
  const frequency = $derived(tuned === undefined ? undefined : (frame?.header.provenance[tuned.id] as JsonValue | undefined));

  // Every reading counts for the maximum, also those between two draws.
  $effect(() =>
    session.onFrame(stream.id, (next) => {
      const now = `${tuned === undefined ? "" : next.header.provenance[tuned.id]}:${next.channels.map((channel) => channel.unit).join()}`;
      const held = now === at ? untrack(() => highest) : {};
      at = now;
      highest = Object.fromEntries(next.channels.map((channel) => [channel.id, heldMax(held[channel.id], channel.values[0])]));
    }),
  );
  onMount(() => latestFrames(session, stream.id, (next) => (frame = next)));

  const axis = $derived((session.schema === null ? null : levelAxis(session.values, session.schema)) ?? { min: -120, max: 0 });
  const share = (value: number): number => Math.min(1, Math.max(0, (value - axis.min) / (axis.max - axis.min)));
  const rows = $derived(
    (frame?.channels ?? []).map((channel) => {
      const value = channel.values[0];
      const most = heldMax(highest[channel.id], value);
      return { id: channel.id, name: channelLabel(stream, channel.id), text: levelText(value, channel.unit), share: share(value), most: levelText(most, channel.unit), mostShare: share(most) };
    }),
  );

  const row_height = 44;
  function draw(width: number, height: number): HTMLCanvasElement {
    const ratio = pixelRatio();
    const canvas = document.createElement("canvas");
    canvas.width = Math.round(width * ratio);
    canvas.height = Math.round(height * ratio);
    const ctx = canvas.getContext("2d")!;
    ctx.scale(ratio, ratio);
    rows.forEach((row, index) => {
      const top = 8 + index * Math.min(row_height, (height - 8) / rows.length);
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.font = `600 13px ${plot_font}`;
      ctx.textAlign = "left";
      ctx.fillText(row.name, 8, top + 12);
      ctx.textAlign = "right";
      ctx.fillText(`${row.text}, max ${row.most}`, width - 8, top + 12);
      ctx.fillStyle = cssColor("--border", "#c9ccd2");
      ctx.fillRect(8, top + 18, width - 16, 10);
      ctx.fillStyle = cssColor("--uplot-trace-1", "#0057b8");
      ctx.fillRect(8, top + 18, (width - 16) * row.share, 10);
      ctx.fillStyle = cssColor("--text", "#1b1f24");
      ctx.fillRect(7 + (width - 16) * row.mostShare, top + 15, 2, 16);
    });
    return canvas;
  }

  const tile = getContext<TileExports | undefined>("exports");
  const picture = (): ViewPicture | null => (frame === null ? null : { subject: "", frame, stream, parts: [{ caption: "Level", aspect: 3, draw }], traces: [], markers: [], facts: [] });
  onMount(() => tile?.tools({ controls: viewControls, menu: () => [], picture }));
</script>

{#snippet viewControls()}
  <button title="Forget the highest levels" onclick={() => (highest = {})}>Reset max</button>
{/snippet}

{#if frame === null}
  <p class="note">Waiting for a reading…</p>
{:else}
  <div class="levels" data-testid="levels">
    {#if typeof frequency === "number"}<p class="tuned">{formatQuantity(frequency, "Hz")}</p>{/if}
    {#each rows as row (row.id)}
      <div class="level" data-channel={row.id}>
        <span class="name">{row.name}</span>
        <output class="value" aria-label={row.name}>{row.text}</output>
        <span class="most">max {row.most}</span>
        <span class="bar" aria-hidden="true">
          <span class="fill" style:width="{100 * row.share}%"></span>
          <span class="tick" style:left="{100 * row.mostShare}%"></span>
        </span>
      </div>
    {/each}
  </div>
{/if}

<style>
  .note {
    margin: auto;
    color: var(--text-dim);
  }
  .levels {
    display: flex;
    flex-direction: column;
    gap: 0.8rem;
    flex: 1;
    min-height: 0;
    overflow: auto;
    padding: 0.6rem 1rem;
    font-variant-numeric: tabular-nums;
  }
  .tuned {
    margin: 0;
    font-size: 1.2em;
    font-weight: 600;
  }
  .level {
    display: grid;
    grid-template-columns: 1fr auto auto;
    align-items: baseline;
    column-gap: 1rem;
  }
  .name {
    color: var(--text-dim);
  }
  .value {
    font-size: 1.8em;
    font-weight: 600;
  }
  .most {
    min-width: 8rem;
    text-align: right;
    color: var(--text-dim);
  }
  .bar {
    position: relative;
    grid-column: 1 / -1;
    height: 0.7rem;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
  }
  .fill {
    position: absolute;
    inset: 0 auto 0 0;
    background: var(--uplot-trace-1);
  }
  .tick {
    position: absolute;
    top: -0.15rem;
    bottom: -0.15rem;
    width: 2px;
    margin-left: -1px;
    background: var(--text);
  }
</style>
