<script lang="ts">
  import type { Tile } from "./lib/layout";
  import TileHandle from "./TileHandle.svelte";
  import type { TileOps } from "./tile_ops";
  import { errorMessage } from "./lib/format";

  // A tile whose device is not open in this server run: the layout names it by address, so the tile keeps its place and
  // offers to open it; there is nothing to watch, hence no error.
  let { tile, ops }: { tile: Tile; ops: TileOps } = $props();

  let opening = $state(false);
  let failure = $state<string | null>(null);

  /** Opens the device; a refusal is shown in the tile. */
  async function open(): Promise<void> {
    opening = true;
    failure = null;
    try {
      await ops.onOpen();
    } catch (reason) {
      failure = errorMessage(reason);
    }
    opening = false;
  }

  let handle = $state<ReturnType<typeof TileHandle> | undefined>(undefined);

  /** Moves the focus to this tile when it is pressed or when focus enters it. */
  const focus = (): void => {
    if (!ops.focused) {
      ops.onFocus();
    }
  };
</script>

<section class="tile" class:focused={ops.focused} data-tile-id={tile.id} data-focused={ops.focused ? "true" : "false"} data-device-open="false" aria-label="Tile {ops.index}" onpointerdown={focus} onfocusin={focus}>
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <header class="thead" onpointerdown={ops.onDrag} oncontextmenu={(event) => handle?.open(event)}>
    <TileHandle bind:this={handle} {ops} />
    <select aria-label="Device of tile {ops.index}" value={tile.device} onfocus={ops.onDevices} onchange={(event) => ops.onPatch({ device: event.currentTarget.value, stream: "" })}>
      {#each ops.devices as device (device.id)}
        <option value={device.address}>{device.name}</option>
      {/each}
      <option value={tile.device}>{tile.device} (not open)</option>
    </select>
    <span class="spacer"></span>
    <button aria-label={ops.maximized ? `Restore tile ${ops.index}` : `Maximize tile ${ops.index}`} title={ops.maximized ? "Restore (Alt+M)" : "Maximize (Alt+M)"} aria-pressed={ops.maximized} onclick={ops.onMaximize}>⤢</button>
    <button aria-label="Close tile {ops.index}" title="Close tile" disabled={!ops.canClose} onclick={ops.onClose}>×</button>
  </header>
  <div class="tile-body not-open">
    <p role="status">Device {tile.device} is not open.</p>
    {#if ops.closedReason !== ""}
      <p role="alert">{ops.closedReason}</p>
    {/if}
    <button onclick={open} disabled={opening}>Open</button>
    {#if failure !== null}
      <p role="alert">{failure}</p>
    {/if}
  </div>
</section>

<style>
  .tile {
    flex: 1;
    min-width: 0;
    min-height: 0;
    display: flex;
    flex-direction: column;
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    overflow: hidden;
  }
  .tile.focused {
    border-color: var(--accent);
    box-shadow: inset 0 0 0 2px var(--accent);
  }
  .thead {
    display: flex;
    align-items: center;
    gap: 0.3rem;
    padding: 0.15rem 0.3rem;
    background: var(--surface-2);
    flex: none;
    cursor: grab;
    user-select: none;
    touch-action: none;
    font-size: 0.85em;
  }
  .thead select {
    padding: 0.05rem 0.2rem;
    font-size: 0.9em;
    min-width: 0;
    max-width: 11rem;
  }
  .thead button {
    padding: 0 0.4rem;
  }
  .spacer {
    margin-left: auto;
  }
  .tile-body {
    flex: 1;
    min-height: 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    gap: var(--gap);
    padding: var(--pad);
  }
</style>
