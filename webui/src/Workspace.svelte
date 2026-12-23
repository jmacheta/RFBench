<script lang="ts">
  import { keepColors } from "./lib/name";
  import { onDestroy, onMount, setContext, untrack } from "svelte";
  import Rail from "./Rail.svelte";
  import Tree from "./Tree.svelte";
  import Divider from "./Divider.svelte";
  import { loadPanelPrefs, panel_width, savePanelPrefs, type PanelPrefs } from "./lib/panel_prefs";
  import { errorMessage } from "./lib/format";
  import { downloadBlob } from "./lib/download";
  import {
    addTab,
    applyPreset,
    closeTile,
    followMode,
    freshIds,
    makeTile,
    minSize,
    parseWorkspace,
    retarget,
    serialiseWorkspace,
    setSizes,
    splitTile,
    tabShowing,
    tabTitle,
    tilesOf,
    updateTile,
    type Direction,
    type Layout,
    type LayoutNode,
    type Tile,
    type Workspace,
  } from "./lib/layout";
  import { idOf, openDevicesOf, type ListedDevice, type OpenDevice } from "./lib/devices";
  import type { SchemaJson } from "./lib/panel";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";
  import { kindSignature, offersOf, startPreset } from "./lib/views";
  import { loadWorkspace, saveWorkspace } from "./lib/workspace_store";
  import type { SchemeChoice } from "./lib/theme";
  import type { ProtocolClient } from "./lib/protocol";
  import type { TileOps } from "./tile_ops";

  // The workspace: tabs of split-tree layouts, the device panel over the plots or pinned beside them, and
  // the focused tile's device the one its card rings.
  let {
    client,
    pool,
    deviceId,
    scheme,
    schemeChoice,
    onScheme,
  }: {
    client: ProtocolClient;
    pool: SessionPool;
    deviceId: string;
    scheme: "light" | "dark";
    schemeChoice: SchemeChoice;
    onScheme: (choice: SchemeChoice) => void;
  } = $props();

  // The panel is hidden by default; one ☰ brings it, over the plots or, pinned, beside them.
  let prefs = $state<PanelPrefs>(loadPanelPrefs());
  // svelte-ignore state_referenced_locally
  let railOpen = $state(prefs.pinned);
  let workArea = $state<HTMLDivElement | null>(null);
  let workWidth = $state(0);
  // A narrow window leaves the plots their room.
  const railWidth = $derived(Math.min(prefs.width, Math.max(panel_width.min, (workWidth || Infinity) - panel_width.plots)));

  function setPrefs(patch: Partial<PanelPrefs>): void {
    prefs = { ...prefs, ...patch };
    savePanelPrefs(prefs);
  }

  // A device opened by another client since shows when the panel opens.
  $effect(() => {
    if (railOpen) {
      untrack(() => void listDevices());
    }
  });

  // The tiles find the pool in the context.
  // svelte-ignore state_referenced_locally
  setContext("pool", pool);

  let workspace = $state<Workspace>(loadWorkspace());
  let focusId = $state<string | null>(null);
  let maximizedId = $state<string | null>(null);
  let notice = $state<string | null>(null);
  // The open devices of this server run; a layout names a device by its address and the session id is looked up here.
  let devices = $state<OpenDevice[]>([]);
  let listed = $state(false);
  // Why a device was lost, by its address: the tiles and cards say it until the device opens again.
  let closedReasons = $state<Record<string, string>>({});
  // The address of the device the page was opened for, known once `devices.list` has it.
  let routeKey = $state<string | null>(null);
  let routeSession = $state<DeviceSession | null>(null);

  // The tab of the device the page was opened for is shown once, when the page comes up.
  let entered = false;

  const tab = $derived(workspace.tabs[workspace.active] as Layout | undefined);
  const tiles = $derived(tab === undefined ? [] : tilesOf(tab.root));
  const shown = $derived(maximizedId === null ? null : (tiles.find((candidate) => candidate.id === maximizedId) ?? null));
  const focused = $derived(tiles.find((candidate) => candidate.id === focusId) ?? tiles[0]);
  // The device the page's actions start from: the focused tile's, or the page's own while the tab is made.
  const focusDevice = $derived(focused?.device ?? routeKey);
  const focusSessionId = $derived(focusDevice === null ? null : idOf(devices, focusDevice));

  // The device the layout actions and Alt+R/Alt+S act on: the focused tile's. Focusing a tile whose device is not open
  // keeps the previous device until that device closes, so the actions stay on a device that exists.
  let barDeviceId = $state<string | null>(null);
  $effect(() => {
    const id = focusSessionId;
    if (id !== null) {
      barDeviceId = id;
    } else if (barDeviceId !== null && !devices.some((entry) => entry.id === barDeviceId)) {
      barDeviceId = null;
    }
  });

  // The address of that device: presets, Reset and new tabs are built for it.
  const barAddress = $derived(devices.find((entry) => entry.id === barDeviceId)?.address ?? null);

  let focusSession = $state<DeviceSession | null>(null);
  $effect(() => {
    const id = barDeviceId;
    if (id === null) {
      focusSession = null;
      return;
    }
    focusSession = pool.acquire(id);
    return () => {
      pool.release(id);
    };
  });

  // The route's device, once it is found in the list: the page's first tab is made from its schema.
  $effect(() => {
    if (routeKey === null && listed) {
      routeKey = devices.find((entry) => entry.id === deviceId)?.address ?? null;
    }
  });
  $effect(() => {
    if (routeKey === null) {
      return;
    }
    const id = deviceId;
    routeSession = pool.acquire(id);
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
   * The tree a new tab of a device starts with: the kind's saved default pointed at the device, or its start preset.
   *
   * @param device the device id
   * @param schema its schema
   *
   * @return the tree
   */
  function startTree(device: string, schema: SchemaJson): LayoutNode {
    const offers = offersOf(schema);
    const saved = workspace.defaults[kindSignature(schema)];
    return saved === undefined ? applyPreset(startPreset(schema), device, offers) : retarget(freshIds(saved), device, offers);
  }

  // The page's device gets a tab the first time its schema is known: the active one when a tab already shows it.
  $effect(() => {
    const session = routeSession;
    const key = routeKey;
    if (session === null || key === null || session.schema === null) {
      return;
    }
    const schema = session.schema;
    untrack(() => {
      const at = tabShowing(workspace, key);
      if (at < 0) {
        commit(addTab(workspace, startTree(key, schema)));
        entered = true;
      } else if (!entered) {
        entered = true;
        const activeShows = tab !== undefined && tilesOf(tab.root).some((candidate) => candidate.device === key);
        if (!activeShows) {
          commit({ ...workspace, active: at });
        }
        focusId = tilesOf(workspace.tabs[workspace.active].root).find((candidate) => candidate.device === key)?.id ?? null;
      }
    });
  });

  /** Reads the open devices: the device selects of the tiles, the session ids of the layout's addresses. */
  async function listDevices(): Promise<void> {
    try {
      const result = await client.request<{ devices: ListedDevice[] }>("devices.list");
      devices = openDevicesOf(result.devices);
      keepColors(devices.map((entry) => entry.id));
      listed = true;
    } catch {
      // the selects keep the devices they have
    }
  }

  onMount(() => {
    void listDevices();
    // A device that closes turns its tiles into "not open" tiles.
    return client.on("device.closed", (params) => {
      const { device, reason } = params as { device: string; reason?: { message: string } | null };
      const lost = devices.find((entry) => entry.id === device);
      if (lost !== undefined) {
        closedReasons[lost.address] = reason?.message ?? "";
      }
      void listDevices();
    });
  });

  /** The tab titles: the tab's name or the display names of its devices. */
  const titleOf = (index: number): string => tabTitle(workspace.tabs[index], (address) => devices.find((entry) => entry.address === address)?.name ?? address);

  /**
   * Opens the device a tile names and puts the tile on the address the list gives it (one device may be reachable at two).
   *
   * @param tileId the tile
   */
  async function openTileDevice(tileId: string): Promise<void> {
    const tile = tiles.find((candidate) => candidate.id === tileId);
    if (tile === undefined) {
      return;
    }
    const result = await client.request<{ device: string }>("device.open", { address: tile.device });
    await listDevices();
    const address = devices.find((entry) => entry.id === result.device)?.address;
    if (address !== undefined && address !== tile.device) {
      patchTile(tileId, { device: address });
    }
  }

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
    const tileSession = pool.peek(idOf(devices, tile.device) ?? "");
    const offers = tileSession?.schema == null ? [] : offersOf(tileSession.schema);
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

  /**
   * Gives a device's tiles in the active tab the layout of what it offers now; every tile asks, the first one acts.
   *
   * @param device the device address
   * @param schema its schema
   *
   * @return whether the tree changed, so the asking tile is no longer the one to adjust
   */
  function onSchema(device: string, schema: SchemaJson): boolean {
    const before = tab;
    const next = before === undefined ? null : followMode(before, device, offersOf(schema), () => startTree(device, schema));
    if (before === undefined || next === null) {
      return false;
    }
    commit({ ...workspace, tabs: workspace.tabs.map((entry, index) => (index === workspace.active ? next : entry)) });
    if (next.root === before.root) {
      return false;
    }
    focusId = null;
    maximizedId = null;
    return true;
  }

  /** What a tile of this tab may do and show. */
  function opsFor(id: string): TileOps {
    const index = tiles.findIndex((candidate) => candidate.id === id);
    return {
      index: index + 1,
      sessionId: index < 0 ? null : idOf(devices, tiles[index].device),
      closedReason: index < 0 ? "" : (closedReasons[tiles[index].device] ?? ""),
      onOpen: () => openTileDevice(id),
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
      onSchema: (schema) => index >= 0 && onSchema(tiles[index].device, schema),
    };
  }

  const resize = (path: number[], sizes: number[]): void => {
    if (tab !== undefined) {
      setRoot(setSizes(tab.root, path, sizes));
    }
  };

  /** Replaces the tab's layout by a preset for the focused tile's device. */
  function usePreset(id: string): void {
    if (tab === undefined || focusSchema === null || barAddress === null) {
      return;
    }
    setRoot(applyPreset(id, barAddress, offersOf(focusSchema)));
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
    if (tab !== undefined && focusSchema !== null && barAddress !== null) {
      setRoot(startTree(barAddress, focusSchema));
      focusId = null;
      maximizedId = null;
    }
  }

  /** Adds a tab with the start layout of the focused device. */
  function newTab(): void {
    if (focusSchema !== null && barAddress !== null) {
      commit(addTab(workspace, startTree(barAddress, focusSchema)));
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
    downloadBlob(new Blob([serialiseWorkspace(workspace)], { type: "application/json" }), "rfbench-layout.json");
  }

  /** Reads a layout file the user chose and replaces the workspace by it. */
  async function importLayout(file: File): Promise<void> {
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

  /** A press outside the open panel hides it unless it is pinned; a press on the panel acts on its controls. */
  function onZoneMousedown(event: MouseEvent): void {
    if (!railOpen || prefs.pinned) {
      return;
    }
    const target = event.target;
    if (!(target instanceof Element) || target.closest(".rail-dock") === null) {
      railOpen = false;
    }
  }

  /** Alt+1 … 9 focuses a tile, Alt+M maximizes or restores the focused one, Alt+R runs or stops and Alt+S starts a single sweep. */
  function onKeydown(event: KeyboardEvent): void {
    if (!event.altKey) {
      return;
    }
    const key = event.key.toLowerCase();
    if ((key === "r" || key === "s") && focusSession !== null && focusSession.hasControl) {
      if (key === "r") {
        void focusSession.setContinuous(focusSession.continuous !== true);
      } else {
        void focusSession.runSingle();
      }
      event.preventDefault();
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

  // The grid needs at least this much room; a smaller area scrolls.
  const least = $derived(tab === undefined ? { width: 0, height: 0 } : minSize(shown ?? tab.root));
  onDestroy(() => {
    focusSession = null;
  });
</script>

<svelte:window onkeydown={onKeydown} />

{#if !listed}
  <p>Reading the open devices…</p>
{:else if routeKey === null}
  <div class="not-open">
    <h2>Device {deviceId} is not open</h2>
    <p role="status">The server has no open device with this id.</p>
    <button onclick={() => (window.location.hash = "#/")}>All devices</button>
  </div>
{:else}
<div class="device-screen">
  <!-- svelte-ignore a11y_no_static_element_interactions -->
  <div class="work-area" bind:this={workArea} bind:clientWidth={workWidth} onmousedown={onZoneMousedown}>
    {#if railOpen}
      <div class="rail-dock" class:pinned={prefs.pinned}>
        <div class="rail-box" style:width="{railWidth}px">
          <Rail
            {tiles}
            {devices}
            focusedAddress={focused?.device ?? null}
            {client}
            onOpened={() => void listDevices()}
            {schemeChoice}
            {onScheme}
            onPreset={usePreset}
            onSaveDefault={saveDefault}
            onReset={reset}
            onExport={exportLayout}
            onImport={importLayout}
            {notice}
            {kind}
            layoutReady={focusSchema !== null && offersOf(focusSchema).length > 0}
            pinned={prefs.pinned}
            onPin={() => setPrefs({ pinned: !prefs.pinned })}
            collapsed={prefs.collapsed}
            onCollapse={(address) => setPrefs({ collapsed: prefs.collapsed.includes(address) ? prefs.collapsed.filter((entry) => entry !== address) : [...prefs.collapsed, address] })}
            onClose={() => (railOpen = false)}
          />
        </div>
        <Divider
          row
          sizes={[railWidth, Math.max(0, workWidth - railWidth)]}
          index={0}
          mins={[panel_width.min, panel_width.plots]}
          label="Resize the device panel"
          total={() => workArea?.clientWidth ?? 0}
          onSizes={([width]) => setPrefs({ width: Math.round(Math.min(panel_width.max, width)) })}
          onReset={() => setPrefs({ width: panel_width.initial })}
        />
      </div>
    {/if}
    <div class="plot-zone">
      <button class="rail-btn" aria-label="Show the device rail" title="Show the device rail" hidden={railOpen} onclick={() => (railOpen = true)}>☰</button>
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
</div>
{/if}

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
    position: relative;
    flex: 1;
    min-height: 0;
    display: flex;
    gap: var(--gap);
  }
  .plot-zone {
    position: relative;
    flex: 1;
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
  /* The one ☰ at the top left; the tabs leave it room, so it covers no plot's content. */
  .rail-btn {
    position: absolute;
    top: 0.35rem;
    left: 0.45rem;
    z-index: 20;
    padding: 0.1rem 0.45rem;
    background: var(--surface-2);
  }
  /* The panel and its divider: over the plots, or, pinned, beside them. */
  .rail-dock {
    position: absolute;
    top: 0;
    bottom: 0;
    left: 0;
    z-index: 30;
    display: flex;
    min-height: 0;
  }
  .rail-dock.pinned {
    position: static;
    flex: none;
  }
  .rail-box {
    display: flex;
    min-height: 0;
  }
  .tabs {
    display: flex;
    gap: 2px;
    align-items: flex-end;
    flex: none;
    overflow-x: auto;
    border-bottom: var(--border-w) solid var(--border);
    padding-left: 2.4rem;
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
</style>
