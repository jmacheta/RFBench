<script lang="ts">
  import { onDestroy, onMount, setContext, untrack } from "svelte";
  import DeviceBar from "./DeviceBar.svelte";
  import Sidebar from "./Sidebar.svelte";
  import Tree from "./Tree.svelte";
  import { errorMessage, formatQuantity, formatValue } from "./lib/format";
  import {
    addTab,
    applyPreset,
    closeTile,
    freshIds,
    makeTile,
    minSize,
    parseWorkspace,
    presets,
    retarget,
    serialiseWorkspace,
    setSizes,
    splitTile,
    tabShowing,
    tabTitle,
    tilesOf,
    updateTile,
    type Direction,
    type LayoutNode,
    type Tile,
    type Workspace,
  } from "./lib/layout";
  import { displayName } from "./lib/name";
  import type { SchemaJson } from "./lib/panel";
  import { deviceNames, type DeviceSession, type SessionPool } from "./lib/session.svelte";
  import { kindSignature, offersOf } from "./lib/views";
  import { loadWorkspace, saveWorkspace } from "./lib/workspace_store";
  import type { ProtocolClient } from "./lib/protocol";
  import type { TileOps } from "./tile_ops";

  // The workspace of doc/webui.md#workspace: tabs of split-tree layouts, the focused tile's device driving the settings
  // line, the status strip and the softkey sidebar.
  let { client, pool, deviceId, scheme }: { client: ProtocolClient; pool: SessionPool; deviceId: string; scheme: "light" | "dark" } = $props();

  // The tiles find the pool in the context.
  // svelte-ignore state_referenced_locally
  setContext("pool", pool);

  let workspace = $state<Workspace>(loadWorkspace());
  let focusId = $state<string | null>(null);
  let maximizedId = $state<string | null>(null);
  let notice = $state<string | null>(null);
  let devices = $state<{ id: string; name: string }[]>([]);
  let importInput = $state<HTMLInputElement | null>(null);

  // The tab of the device the page was opened for is shown once, when the page comes up.
  let entered = false;

  const tab = $derived(workspace.tabs[workspace.active] as { name: string; root: LayoutNode } | undefined);
  const tiles = $derived(tab === undefined ? [] : tilesOf(tab.root));
  const shown = $derived(maximizedId === null ? null : (tiles.find((candidate) => candidate.id === maximizedId) ?? null));
  const focused = $derived(tiles.find((candidate) => candidate.id === focusId) ?? tiles[0]);
  // The device that drives the bar and the sidebar: the focused tile's, or the page's own while the tab is made.
  const focusDevice = $derived(focused?.device ?? deviceId);

  let focusSession = $state<DeviceSession | null>(null);
  $effect(() => {
    const id = focusDevice;
    const session = pool.acquire(id);
    focusSession = session;
    return () => {
      pool.release(id);
    };
  });

  const focusSchema = $derived<SchemaJson | null>(focusSession?.schema ?? null);
  const kind = $derived(focusSchema === null ? null : kindSignature(focusSchema));

  /**
   * Stores a new workspace in memory and in localStorage.
   *
   * @param next the workspace
   */
  function commit(next: Workspace): void {
    workspace = next;
    saveWorkspace(next);
  }

  /**
   * Replaces the tree of the active tab.
   *
   * @param root the new tree
   */
  function setRoot(root: LayoutNode): void {
    commit({ ...workspace, tabs: workspace.tabs.map((entry, index) => (index === workspace.active ? { ...entry, root } : entry)) });
  }

  /**
   * The tree a new tab of a device starts with: the kind's saved default pointed at the device, or one tile.
   *
   * @param device the device id
   * @param schema its schema
   *
   * @return the tree
   */
  function startTree(device: string, schema: SchemaJson): LayoutNode {
    const offers = offersOf(schema);
    const saved = workspace.defaults[kindSignature(schema)];
    return saved === undefined ? applyPreset("1", device, offers) : retarget(freshIds(saved), device, offers);
  }

  // The page's device gets a tab the first time its schema is known: the active one when a tab already shows it.
  $effect(() => {
    const session = focusSession;
    if (session === null || session.deviceId !== deviceId || session.schema === null) {
      return;
    }
    const schema = session.schema;
    untrack(() => {
      const at = tabShowing(workspace, deviceId);
      if (at < 0) {
        commit(addTab(workspace, startTree(deviceId, schema)));
        entered = true;
      } else if (!entered) {
        entered = true;
        const activeShows = tab !== undefined && tilesOf(tab.root).some((candidate) => candidate.device === deviceId);
        if (!activeShows) {
          commit({ ...workspace, active: at });
        }
      }
    });
  });

  /** Reads the open devices for the device selects of the tiles. */
  async function listDevices(): Promise<void> {
    try {
      const result = await client.request<{ devices: { device: string; address: string; label?: string; serial?: string }[] }>("devices.list");
      devices = result.devices.map((entry) => ({ id: entry.device, name: displayName(entry.label, entry.serial, entry.address) }));
    } catch {
      // the selects keep the devices they have
    }
  }

  onMount(() => {
    void listDevices();
  });

  /** The tab titles: the tab's name or the display names of its devices. */
  const titleOf = (index: number): string => tabTitle(workspace.tabs[index], (device) => deviceNames[device] ?? devices.find((entry) => entry.id === device)?.name ?? device);

  /** Changes a tile; a settings patch arrives as the whole new `settings`. */
  function patchTile(id: string, patch: Partial<Omit<Tile, "t" | "id">>): void {
    if (tab !== undefined) {
      setRoot(updateTile(tab.root, id, patch));
    }
  }

  /**
   * Splits a tile: the new tile shows the device's next offer after the tile's own.
   *
   * @param id the tile
   * @param dir the direction
   */
  function split(id: string, dir: Direction): void {
    const tile = tiles.find((candidate) => candidate.id === id);
    if (tab === undefined || tile === undefined) {
      return;
    }
    const offers = pool.peek(tile.device)?.schema === null || pool.peek(tile.device) === undefined ? [] : offersOf(pool.peek(tile.device)!.schema as SchemaJson);
    const at = offers.findIndex((offer) => offer.stream === tile.stream && offer.view === tile.view);
    const next = offers.length === 0 ? { stream: tile.stream, view: tile.view } : offers[(at + 1) % offers.length];
    const fresh = makeTile(tile.device, next.stream, next.view);
    setRoot(splitTile(tab.root, id, dir, fresh));
    focusId = fresh.id;
  }

  /** Closes a tile; the last one of a tab stays. */
  function close(id: string): void {
    if (tab !== undefined && tiles.length > 1) {
      setRoot(closeTile(tab.root, id));
      if (focusId === id) {
        focusId = null;
      }
      if (maximizedId === id) {
        maximizedId = null;
      }
    }
  }

  const toggleMaximize = (id: string): void => {
    maximizedId = maximizedId === id ? null : id;
    focusId = id;
  };

  /** What a tile of this tab may do and show. */
  function opsFor(id: string): TileOps {
    const index = tiles.findIndex((candidate) => candidate.id === id);
    return {
      index: index + 1,
      focused: focused?.id === id,
      maximized: maximizedId === id,
      canClose: tiles.length > 1,
      devices,
      onFocus: () => (focusId = id),
      onPatch: (patch) => patchTile(id, patch),
      onSplit: (dir) => split(id, dir),
      onMaximize: () => toggleMaximize(id),
      onClose: () => close(id),
      onDevices: () => void listDevices(),
    };
  }

  const resize = (path: number[], sizes: number[]): void => {
    if (tab !== undefined) {
      setRoot(setSizes(tab.root, path, sizes));
    }
  };

  /** Replaces the tab's layout by a preset for the focused tile's device. */
  function usePreset(id: string): void {
    if (tab === undefined || focusSchema === null) {
      return;
    }
    setRoot(applyPreset(id, focusDevice, offersOf(focusSchema)));
    focusId = null;
    maximizedId = null;
  }

  /** Keeps the active tab's layout as the default of the focused device's kind. */
  function saveDefault(): void {
    if (tab !== undefined && kind !== null) {
      commit({ ...workspace, defaults: { ...workspace.defaults, [kind]: tab.root } });
      notice = `Saved as the default for ${kind}.`;
    }
  }

  /** Returns the active tab to the default of the focused device's kind. */
  function reset(): void {
    if (tab !== undefined && focusSchema !== null) {
      setRoot(startTree(focusDevice, focusSchema));
      focusId = null;
      maximizedId = null;
    }
  }

  /** Adds a tab with the start layout of the focused device. */
  function newTab(): void {
    if (focusSchema !== null) {
      commit(addTab(workspace, startTree(focusDevice, focusSchema)));
      focusId = null;
      maximizedId = null;
    }
  }

  function selectTab(index: number): void {
    commit({ ...workspace, active: index });
    focusId = null;
    maximizedId = null;
  }

  function closeTab(index: number): void {
    if (workspace.tabs.length < 2) {
      return;
    }
    const tabs = workspace.tabs.filter((_, at) => at !== index);
    commit({ ...workspace, tabs, active: Math.min(index <= workspace.active ? Math.max(0, workspace.active - 1) : workspace.active, tabs.length - 1) });
    focusId = null;
    maximizedId = null;
  }

  /** Downloads the workspace as a layout file. */
  function exportLayout(): void {
    const link = document.createElement("a");
    link.href = URL.createObjectURL(new Blob([serialiseWorkspace(workspace)], { type: "application/json" }));
    link.download = "rfbench-layout.json";
    link.click();
    URL.revokeObjectURL(link.href);
  }

  /** Reads a layout file the user chose and replaces the workspace by it. */
  async function importLayout(event: Event & { currentTarget: HTMLInputElement }): Promise<void> {
    const file = event.currentTarget.files?.[0];
    event.currentTarget.value = "";
    if (file === undefined) {
      return;
    }
    try {
      const imported = parseWorkspace(await file.text());
      if (imported === null || imported.tabs.length === 0) {
        notice = "The file is not a layout this version reads.";
        return;
      }
      commit(imported);
      focusId = null;
      maximizedId = null;
      notice = `Imported ${imported.tabs.length} tab${imported.tabs.length === 1 ? "" : "s"}.`;
    } catch (reason) {
      notice = errorMessage(reason);
    }
  }

  /** Alt+1 … 9 focuses a tile, Alt+M maximizes or restores the focused one. */
  function onKeydown(event: KeyboardEvent): void {
    if (!event.altKey) {
      return;
    }
    if (/^[1-9]$/.test(event.key) && tiles[Number(event.key) - 1] !== undefined) {
      focusId = tiles[Number(event.key) - 1].id;
      event.preventDefault();
    } else if (event.key.toLowerCase() === "m" && focused !== undefined) {
      toggleMaximize(focused.id);
      event.preventDefault();
    }
  }

  // The grid needs at least this much room; a smaller area scrolls (doc/webui.md#workspace).
  const least = $derived(tab === undefined ? { width: 0, height: 0 } : minSize(shown ?? tab.root));
  onDestroy(() => {
    focusSession = null;
  });
</script>

<svelte:window onkeydown={onKeydown} />

<div class="device-screen">
  {#if focusSession !== null}
    <DeviceBar session={focusSession} />
  {/if}
  <div class="work-area">
    {#if focusSession !== null}
      {#key focusSession.deviceId}
        <Sidebar session={focusSession} />
      {/key}
    {/if}
    <div class="plot-zone">
      <div class="tabs" role="tablist" aria-label="Layouts">
        {#each workspace.tabs as _, index (index)}
          <span class="tab" class:active={index === workspace.active}>
            <button role="tab" aria-selected={index === workspace.active} onclick={() => selectTab(index)}>{titleOf(index)}</button>
            {#if workspace.tabs.length > 1}
              <button class="tab-close" aria-label="Close tab {titleOf(index)}" title="Close tab" onclick={() => closeTab(index)}>×</button>
            {/if}
          </span>
        {/each}
        <button class="tab-add" aria-label="New tab" title="New tab with this device's layout" onclick={newTab} disabled={focusSchema === null}>+</button>
      </div>
      <div class="layout-bar" role="toolbar" aria-label="Layout">
        <span class="layout-label" title={kind ?? ""}>Layout</span>
        {#each presets as preset (preset.id)}
          <button aria-label="Preset {preset.label}" title="Preset {preset.label}" onclick={() => usePreset(preset.id)} disabled={focusSchema === null}>{preset.label}</button>
        {/each}
        <span class="spacer"></span>
        {#if notice !== null}
          <span class="notice" role="status">{notice}</span>
        {/if}
        <button onclick={saveDefault} disabled={kind === null} title="Keep this layout for devices of kind {kind ?? ''}">Save as default for this kind</button>
        <button onclick={reset} disabled={kind === null} title="Back to the default of this kind">Reset</button>
        <button onclick={exportLayout}>Export</button>
        <button onclick={() => importInput?.click()}>Import</button>
        <input bind:this={importInput} type="file" accept="application/json,.json" hidden aria-label="Layout file" onchange={importLayout} />
      </div>
      <div class="grid-scroll">
        {#if tab === undefined}
          <p>Waiting for the device schema…</p>
        {:else}
          <div class="grid" style:min-width="{least.width}px" style:min-height="{least.height}px">
            {#if shown !== null}
              <Tree node={shown} {scheme} {opsFor} onResize={resize} />
            {:else}
              {#key workspace.active}
                <Tree node={tab.root} {scheme} {opsFor} onResize={resize} />
              {/key}
            {/if}
          </div>
        {/if}
      </div>
    </div>
  </div>
  {#if focusSession !== null && focusSession.detailsOpen}
    <div class="details-zone">
      {#if focusSession.valueIds.length === 0}
        <p>No values yet.</p>
      {:else}
        <ul class="values-list" aria-label="Device values">
          {#each focusSession.valueIds as id (id)}
            <li>
              {id} = {typeof focusSession.values[id] === "number" ? formatQuantity(focusSession.values[id], focusSession.units[id] ?? "") : formatValue(focusSession.values[id])}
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
  .tabs {
    display: flex;
    gap: 2px;
    align-items: flex-end;
    flex: none;
    overflow-x: auto;
    border-bottom: var(--border-w) solid var(--border);
  }
  .tab {
    display: flex;
    align-items: center;
    background: var(--surface-2);
    border: var(--border-w) solid var(--border);
    border-bottom: none;
    border-radius: var(--radius) var(--radius) 0 0;
    white-space: nowrap;
  }
  .tab.active {
    box-shadow: inset 0 2px 0 var(--accent);
  }
  .tab button {
    border: none;
    background: none;
    box-shadow: none;
    padding: 0.2rem 0.6rem;
  }
  .tab:not(.active) button[role="tab"] {
    color: var(--text-dim);
  }
  .tab .tab-close {
    padding: 0.2rem 0.4rem 0.2rem 0;
    opacity: 0.6;
  }
  .layout-bar {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 0.25rem;
    flex: none;
    font-size: 0.85em;
  }
  .layout-bar button {
    padding: 0.1rem 0.5rem;
  }
  .layout-label {
    color: var(--text-dim);
  }
  .spacer {
    margin-left: auto;
  }
  .notice {
    color: var(--text-dim);
  }
  /* The grid scrolls when its tiles' minimum sizes need more room than the area has. */
  .grid-scroll {
    flex: 1;
    min-height: 0;
    min-width: 0;
    overflow: auto;
    display: flex;
  }
  .grid {
    flex: 1;
    display: flex;
    min-width: 0;
  }
  .details-zone {
    flex: none;
    max-height: 11rem;
    overflow-y: auto;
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
