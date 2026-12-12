<script lang="ts">
  import { onDestroy, setContext } from "svelte";
  import DeviceBar from "./DeviceBar.svelte";
  import Sidebar from "./Sidebar.svelte";
  import Tree from "./Tree.svelte";
  import { formatQuantity, formatValue } from "./lib/format";
  import {
    addTab,
    closeTile,
    makeSplit,
    makeTile,
    replaceTile,
    tabShowing,
    tilesOf,
    updateTile,
    type LayoutNode,
    type Tile,
    type Workspace,
  } from "./lib/layout";
  import type { JsonValue } from "./lib/panel";
  import type { SessionPool } from "./lib/session.svelte";
  import { loadWorkspace, saveWorkspace } from "./lib/workspace_store";
  import { offersOf } from "./lib/views";

  let { pool, deviceId, scheme }: { pool: SessionPool; deviceId: string; scheme: "light" | "dark" } = $props();

  // The tiles find the pool in the context.
  // svelte-ignore state_referenced_locally
  setContext("pool", pool);
  // svelte-ignore state_referenced_locally
  const session = pool.acquire(deviceId);
  onDestroy(() => pool.release(deviceId));

  let workspace = $state<Workspace>(loadWorkspace());
  const tabIndex = $derived(tabShowing(workspace, deviceId));
  const root = $derived(tabIndex < 0 ? null : workspace.tabs[tabIndex].root);

  /**
   * Stores a new tree for this device's tab.
   *
   * @param next the tree
   */
  function setRoot(next: LayoutNode): void {
    workspace = { ...workspace, tabs: workspace.tabs.map((tab, index) => (index === tabIndex ? { ...tab, root: next } : tab)) };
    saveWorkspace(workspace);
  }

  // The first time the device is seen with its schema, it gets a tab: one trace tile per trace stream.
  $effect(() => {
    const schema = session.schema;
    if (schema === null || tabIndex >= 0) {
      return;
    }
    const traces = offersOf(schema)
      .filter((offer) => offer.view === "trace")
      .map((offer) => makeTile(deviceId, offer.stream, offer.view));
    const first = traces.length === 0 ? makeTile(deviceId, "", "") : traces[0];
    workspace = addTab(workspace, traces.length > 1 ? makeSplit("col", traces) : first);
    saveWorkspace(workspace);
  });

  /** The waterfall tile that goes with a trace tile: the same device and stream. */
  const companion = (tile: Tile): Tile | undefined =>
    root === null ? undefined : tilesOf(root).find((other) => other.view === "waterfall" && other.device === tile.device && other.stream === tile.stream);

  /**
   * Switches the waterfall of a trace tile: it appears as a tile under it, and goes when switched off.
   *
   * @param tile the trace tile
   * @param on the switch
   */
  function setWaterfall(tile: Tile, on: boolean): void {
    if (root === null) {
      return;
    }
    const existing = companion(tile);
    if (on && existing === undefined) {
      setRoot(replaceTile(root, tile.id, makeSplit("col", [tile, makeTile(tile.device, tile.stream, "waterfall")], [2.2, 1])));
    } else if (!on && existing !== undefined) {
      setRoot(closeTile(root, existing.id));
    }
  }

  const onSettings = (id: string, patch: Record<string, JsonValue>): void => {
    if (root !== null) {
      const tile = tilesOf(root).find((candidate) => candidate.id === id);
      setRoot(updateTile(root, id, { settings: { ...(tile?.settings ?? {}), ...patch } }));
    }
  };
</script>

<div class="device-screen">
  <DeviceBar {session} />
  <!-- The analyzer view (doc/plan.md#p5l): the sidebar holds the group keys and the open group's fields, the plot
       zone takes the rest. -->
  <div class="work-area">
    <Sidebar {session} />
    <div class="plot-zone">
      {#if session.schema === null}
        <p>Waiting for the device schema…</p>
      {:else if root !== null}
        <Tree node={root} {scheme} {onSettings}>
          {#snippet extra(tile)}
            {#if tile.view === "trace"}
              <label>
                <input type="checkbox" checked={companion(tile) !== undefined} onchange={(event) => setWaterfall(tile, event.currentTarget.checked)} />
                Waterfall
              </label>
            {/if}
          {/snippet}
        </Tree>
      {/if}
      <!-- Room for the traces, markers and measurements of the later steps (doc/plan.md#p6, P5m). -->
      <div class="future-area" aria-label="Room for traces, markers and measurements">Traces, markers and measurements appear here</div>
    </div>
  </div>
  {#if session.detailsOpen}
    <div class="details-zone">
      {#if session.valueIds.length === 0}
        <p>No values yet.</p>
      {:else}
        <ul class="values-list" aria-label="Device values">
          {#each session.valueIds as id (id)}
            <li>
              {id} = {typeof session.values[id] === "number" ? formatQuantity(session.values[id], session.units[id] ?? "") : formatValue(session.values[id])}
            </li>
          {/each}
        </ul>
      {/if}
    </div>
  {/if}
</div>

<style>
  .device-screen {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    overflow: hidden;
  }
  .work-area {
    flex: 1;
    min-height: 0;
    display: grid;
    gap: var(--gap);
    grid-template-columns: 12.5rem minmax(0, 1fr);
  }
  .plot-zone {
    display: flex;
    flex-direction: column;
    gap: var(--gap);
    min-height: 0;
    min-width: 0;
    overflow: hidden;
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    padding: var(--pad);
  }
  .details-zone {
    flex: none;
    max-height: 11rem;
    overflow-y: auto;
  }
  .future-area {
    border: 1px dashed var(--border);
    border-radius: var(--radius);
    color: var(--text-dim);
    font-size: 0.8em;
    padding: 0.3rem 0.8rem;
    text-align: center;
    flex: none;
  }
  .values-list {
    background: var(--surface);
    border: var(--border-w) solid var(--border);
    border-radius: var(--radius);
    padding: var(--pad);
    font-family: var(--font-readout);
    font-size: 0.8em;
    list-style: none;
    margin: 0;
  }
  .values-list li {
    overflow-wrap: anywhere;
  }
</style>
