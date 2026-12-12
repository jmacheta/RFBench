<script lang="ts">
  import { getContext, onDestroy, type Snippet } from "svelte";
  import type { JsonValue } from "./lib/panel";
  import type { Tile } from "./lib/layout";
  import type { SessionPool } from "./lib/session.svelte";
  import { viewsFor } from "./lib/views";
  import { viewComponents } from "./view_components";

  // One tile of the workspace: it holds a share of its device's session and shows the tile's view of the tile's stream.
  let {
    tile,
    scheme,
    onSettings,
    extra,
  }: {
    tile: Tile;
    scheme: "light" | "dark";
    onSettings: (patch: Record<string, JsonValue>) => void;
    extra?: Snippet;
  } = $props();

  const pool = getContext<SessionPool>("pool");
  // The device of a tile does not change while the component lives: the tree keys its tiles by device.
  // svelte-ignore state_referenced_locally
  const deviceId = tile.device;
  const session = pool.acquire(deviceId);
  onDestroy(() => pool.release(deviceId));

  const schema = $derived(session.schema);
  const stream = $derived((schema?.streams ?? []).find((candidate) => candidate.id === tile.stream));
  const View = $derived(viewComponents[tile.view]);
  const accepted = $derived(schema !== null && stream !== undefined && viewsFor(schema, stream).some((view) => view.id === tile.view));
</script>

<div class="tile-body">
  {#if session.error !== null}
    <p role="alert">{session.error}</p>
  {:else if schema === null}
    <p>Waiting for the device schema…</p>
  {:else if stream === undefined}
    <p>No trace streams.</p>
  {:else if !accepted || View === undefined}
    <p>The view {tile.view} does not show the stream {stream.id}.</p>
  {:else}
    <View {session} {stream} settings={tile.settings} {onSettings} {scheme} {extra} />
  {/if}
</div>

<style>
  .tile-body {
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
  }
</style>
