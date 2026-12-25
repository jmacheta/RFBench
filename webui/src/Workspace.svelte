<script lang="ts">
  import { onDestroy, onMount, setContext, tick, untrack } from "svelte";
  import { SvelteMap } from "svelte/reactivity";
  import type { Attachment } from "svelte/attachments";
  import Rail from "./Rail.svelte";
  import Tree from "./Tree.svelte";
  import Tile from "./Tile.svelte";
  import TileClosed from "./TileClosed.svelte";
  import Menu from "./Menu.svelte";
  import Popup from "./Popup.svelte";
  import SettingsMenu from "./SettingsMenu.svelte";
  import TabBar from "./TabBar.svelte";
  import { followDrag } from "./tile_drag";
  import type { MenuItem } from "./lib/menu";
  import Divider from "./Divider.svelte";
  import { loadPanelPrefs, panel_width, savePanelPrefs, type PanelPrefs } from "./lib/panel_prefs";
  import { errorMessage } from "./lib/format";
  import { chips } from "./lib/groups";
  import { isModule } from "./lib/calibration";
  import { displayName, nameParts } from "./lib/name";
  import { chipSummary } from "./lib/summary";
  import { downloadBlob } from "./lib/download";
  import { exportFileName } from "./lib/export";
  import { pictureBlob, type TilePicture } from "./lib/picture";
  import {
    addTab,
    applyPreset,
    closeTile,
    followMode,
    freshIds,
    makeTile,
    minSize,
    moveTile,
    moveToTab,
    presets,
    neighbourOf,
    parseWorkspace,
    placesOf,
    reorderTile,
    retarget,
    serialiseWorkspace,
    setSizes,
    showTile,
    shownOf,
    splitTile,
    tabShowing,
    tilesOf,
    updateTile,
    zoneAt,
    type Direction,
    type Layout,
    type LayoutNode,
    type Side,
    type Tile as TileNode,
    type Workspace,
    type Zone,
  } from "./lib/layout";
  import { deviceLink, idOf, openDevicesOf, type ListedDevice, type OpenDevice } from "./lib/devices";
  import type { SchemaJson } from "./lib/panel";
  import type { DeviceSession, SessionPool } from "./lib/session.svelte";
  import { kindSignature, offersOf, startPreset, views } from "./lib/views";
  import { colorOf, loadWorkspace, rememberNames, saveWorkspace, seenNames, tabTitles } from "./lib/workspace_store";
  import type { SchemeChoice } from "./lib/theme";
  import type { ProtocolClient } from "./lib/protocol";
  import type { PlaceOps, TileOps } from "./tile_ops";

  // The workspace: a top bar with the tabs of split-tree layouts and the page's menus, the device panel docked beside
  // the plots, and the focused tile's device the one whose card is marked and unfolded.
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

  // The panel is docked beside the plots, never over them; collapsed it is a strip.
  let prefs = $state<PanelPrefs>(loadPanelPrefs());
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
    if (prefs.open) {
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
  // The address of the device the page was opened for; null when an old link names a session id nothing has.
  let routeKey = $state<string | null>(null);
  const routeId = $derived(routeKey === null ? null : idOf(devices, routeKey));
  let routeSession = $state<DeviceSession | null>(null);

  // The tab of the device the page was opened for is shown once, when the page comes up.
  let entered = $state(false);

  const tab = $derived(workspace.tabs[workspace.active] as Layout | undefined);
  const tiles = $derived(tab === undefined ? [] : tilesOf(tab.root));
  // The tile each place of the grid draws, in reading order: the tiles a group hides are not mounted.
  const placed = $derived(tab === undefined ? [] : placesOf(tab.root).map(shownOf));
  const shown = $derived(maximizedId === null ? null : (tiles.find((candidate) => candidate.id === maximizedId) ?? null));
  const focused = $derived(placed.find((candidate) => candidate.id === focusId) ?? placed[0]);
  // In a stable order, so that a move in the layout moves no element of this list.
  const mounted = $derived((shown !== null ? [shown] : [...placed]).sort((a, b) => a.id.localeCompare(b.id)));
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
  });

  // The route names the device by its address or by its session id. The page's first tab is made from its schema.
  $effect(() => {
    if (routeKey === null && listed) {
      routeKey = devices.find((entry) => entry.id === deviceId || entry.address === deviceId)?.address ?? (deviceId.includes(":") ? deviceId : null);
    }
  });
  $effect(() => {
    if (routeId !== null) {
      routeSession = pool.acquire(routeId);
    }
  });

  // The browser's tab says what is measured, for a window among many.
  $effect(() => {
    const device = devices.find((entry) => entry.id === barDeviceId);
    const session = focusSession;
    const frequency = session?.schema == null ? undefined : chips(session.schema).find((chip) => chip.id === "frequency");
    const band = session?.schema == null || frequency === undefined ? [] : chipSummary(session.schema, session.values, frequency).slice(0, 2);
    document.title = [device === undefined ? "RFBench" : nameParts(device.name)[0], band.join(", ")].filter((part) => part !== "").join(" · ");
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

  // The page's device gets a tab the first time its schema is known: the active one when a tab already shows it, whose
  // tiles offer to open a device that is closed.
  $effect(() => {
    const key = routeKey;
    const schema = routeSession?.schema ?? null;
    if (key === null) {
      return;
    }
    untrack(() => {
      const at = tabShowing(workspace, key);
      if (at < 0) {
        if (schema !== null) {
          commit(addTab(workspace, startTree(key, schema)));
          entered = true;
        }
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
      rememberNames(devices);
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
  const titleOf = (index: number): string => tabTitles(workspace, devices)[index];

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

  // The devices found but not open, which a tile's device list offers too; a module without a plot and a recording stay out.
  let found = $state<{ address: string; name: string }[]>([]);

  /** Looks for more devices while a tile's device list is open. */
  async function findDevices(): Promise<void> {
    try {
      const result = await client.request<{ devices: (Omit<ListedDevice, "device"> & { open: boolean; in_use: boolean; role?: string })[] }>("devices.discover");
      found = result.devices
        .filter((entry) => !entry.open && !entry.in_use && !isModule(entry) && !entry.address.startsWith("file:"))
        .map((entry) => ({ address: entry.address, name: displayName(entry.label, entry.serial, entry.address) }));
    } catch {
      // the list keeps the open ones
    }
  }

  let opening = $state(false);
  let refusal = $state<string | null>(null);

  /** Opens the device the page's link names, which may answer at another address than the link's. */
  async function openRoute(address: string): Promise<void> {
    opening = true;
    refusal = null;
    try {
      const result = await client.request<{ device: string }>("device.open", { address });
      await listDevices();
      const at = devices.find((entry) => entry.id === result.device)?.address ?? address;
      if (at !== address) {
        window.location.hash = deviceLink(at);
      }
    } catch (reason) {
      refusal = errorMessage(reason);
    }
    opening = false;
  }

  /** Changes a tile; a settings patch arrives as the whole new `settings`. */
  function patchTile(id: string, patch: Partial<Omit<TileNode, "t" | "id">>): void {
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
      // The focus stays in the place when it was a group.
      const beside = placesOf(tab.root).find((place) => place.t === "group" && place.tiles.some((tile) => tile.id === id));
      const next = closeTile(tab.root, id);
      setRoot(next);
      if (focusId === id) {
        const left = beside?.t === "group" ? beside.tiles.filter((tile) => tile.id !== id).map((tile) => tile.id) : [];
        focusId = placesOf(next).map(shownOf).find((tile) => left.includes(tile.id))?.id ?? null;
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

  // A tile names its device only where another one is beside it; the tab and the panel name the only one.
  const severalDevices = $derived(new Set(placed.map((tile) => tile.device)).size > 1);

  /** What a tile of this tab may do and show. */
  function opsFor(id: string): TileOps {
    const index = placed.findIndex((candidate) => candidate.id === id);
    const tile = placed[index];
    return {
      index: index + 1,
      sessionId: tile === undefined ? null : idOf(devices, tile.device),
      closedReason: tile === undefined ? "" : (closedReasons[tile.device] ?? ""),
      onDrag: (event) => drag(event, id),
      moves: () => movesFor(id),
      onOpen: () => openTileDevice(id),
      focused: focused?.id === id,
      maximized: maximizedId === id,
      canClose: tiles.length > 1,
      devices,
      found: found.filter((entry) => idOf(devices, entry.address) === null),
      onFind: () => void findDevices(),
      onShow: (address) => {
        patchTile(id, { device: address, stream: "" });
        openTileDevice(id).catch((reason: unknown) => (closedReasons[address] = errorMessage(reason)));
      },
      named: severalDevices,
      onFocus: () => (focusId = id),
      onPatch: (patch) => patchTile(id, patch),
      onSplit: (dir) => split(id, dir),
      onMaximize: () => toggleMaximize(id),
      onClose: () => close(id),
      onDevices: () => void listDevices(),
      onSchema: (schema) => tile !== undefined && onSchema(tile.device, schema),
      onPicture: (picture) => {
        pictures.set(id, picture);
        return () => {
          if (pictures.get(id) === picture) {
            pictures.delete(id);
          }
        };
      },
    };
  }

  // The layout stays as it is on a page that lost its server: a tile taken out of sight would lose its data.
  let lost = $state(false);
  onMount(() => client.on("connection.lost", () => (lost = true)));

  const movable = $derived(!lost && maximizedId === null && tiles.length > 1);

  const tileTitle = (tile: TileNode): string => `${views.find((view) => view.id === tile.view)?.label ?? tile.view} · ${devices.find((entry) => entry.address === tile.device)?.name ?? tile.device}`;

  /** Shows a tile of a group and focuses it. */
  function show(id: string): void {
    if (tab !== undefined) {
      setRoot(showTile(tab.root, id));
      focusId = id;
    }
  }

  /**
   * Stores the layout after a tile moved. The focus stays with the tile: on the element that had it, when that is still
   * in the tile, else on its handle.
   */
  async function moved(id: string, next: Workspace): Promise<void> {
    if (next === workspace) {
      return;
    }
    const had = document.activeElement;
    commit(next);
    focusId = id;
    await tick();
    const tile = document.querySelector(`[data-tile-id="${id}"]`);
    if (had instanceof HTMLElement && had.isConnected && tile?.contains(had)) {
      had.focus();
    } else {
      tile?.querySelector<HTMLElement>("[data-drag]")?.focus();
    }
  }

  /** The workspace with the active tab's tree replaced; itself when the tree is the same. */
  function withRoot(root: LayoutNode): Workspace {
    return tab === undefined || root === tab.root ? workspace : { ...workspace, tabs: workspace.tabs.map((entry, index) => (index === workspace.active ? { ...entry, root } : entry)) };
  }

  /** A tile moved one step to a side: beyond its neighbour there, else along that edge of the grid. */
  const sideways = (root: LayoutNode, id: string, side: Side): LayoutNode => moveTile(root, id, neighbourOf(root, id, side), side);

  const directions: [Side, string][] = [
    ["left", "left"],
    ["right", "right"],
    ["top", "up"],
    ["bottom", "down"],
  ];

  /** The menu entries that move a tile. */
  function movesFor(id: string): MenuItem[] {
    if (!movable || tab === undefined) {
      return [];
    }
    const root = tab.root;
    const items: MenuItem[] = directions.map(([side, name]) => {
      const next = sideways(root, id, side);
      return { label: `Move ${name}`, reason: next === root ? "it is already there" : undefined, run: () => void moved(id, withRoot(next)) };
    });
    placesOf(root).forEach((place, at) => {
      const members = place.t === "tile" ? [place] : place.tiles;
      if (!members.some((tile) => tile.id === id)) {
        const other = shownOf(place);
        items.push({ label: `Group with tile ${at + 1}: ${tileTitle(other)}`, run: () => void moved(id, withRoot(moveTile(root, id, other.id, "middle"))) });
      } else if (place.t === "group") {
        const own = place.tiles.findIndex((tile) => tile.id === id);
        for (const [step, name] of [[-1, "left"], [1, "right"]] as const) {
          const next = reorderTile(root, id, own + step);
          items.push({ label: `Move tab ${name}`, reason: next === root ? "it is at the end" : undefined, run: () => setRoot(next) });
        }
      }
    });
    workspace.tabs.forEach((_, at) => {
      if (at !== workspace.active) {
        items.push({ label: `Move to tab ${at + 1}: ${titleOf(at)}`, run: () => void moved(id, moveToTab(workspace, id, at)) });
      }
    });
    return items;
  }

  /** Where a dragged tile would go: the workspace after the drop, and the area that shows it beforehand. */
  interface Drop {
    next: Workspace;
    area: DOMRect;
  }

  function dropAt(x: number, y: number, id: string): Drop | null {
    const under = document.elementFromPoint(x, y);
    if (tab === undefined || under === null) {
      return null;
    }
    const root = tab.root;
    const drop = (next: Workspace, area: DOMRect): Drop | null => (next === workspace ? null : { next, area });
    const other = under.closest<HTMLElement>("[data-workspace-tab]");
    if (other !== null) {
      return drop(moveToTab(workspace, id, Number(other.dataset.workspaceTab)), other.getBoundingClientRect());
    }
    const place = under.closest<HTMLElement>("[data-place]");
    if (place === null) {
      return null;
    }
    const target = place.dataset.place as string;
    const strip = under.closest<HTMLElement>("[data-strip]");
    if (strip !== null) {
      // In a strip the tile goes before the first tab whose middle is right of the pointer.
      const others = [...strip.querySelectorAll<HTMLElement>("[data-tab]")].filter((entry) => entry.dataset.tab !== id);
      const at = others.filter((entry) => (entry.getBoundingClientRect().left + entry.getBoundingClientRect().right) / 2 < x).length;
      const member = others[0]?.dataset.tab ?? target;
      const own = others.length < strip.querySelectorAll("[data-tab]").length;
      const next = reorderTile(own ? root : moveTile(root, id, member, "middle"), id, at);
      const edge = at < others.length ? others[at].getBoundingClientRect().left : (others.at(-1)?.getBoundingClientRect().right ?? strip.getBoundingClientRect().left);
      return drop(withRoot(next), new DOMRect(edge - 2, strip.getBoundingClientRect().top, 4, strip.offsetHeight));
    }
    const box = place.getBoundingClientRect();
    const zone: Zone = zoneAt((x - box.left) / box.width, (y - box.top) / box.height);
    const area = new DOMRect(
      box.left + (zone === "right" ? box.width / 2 : 0),
      box.top + (zone === "bottom" ? box.height / 2 : 0),
      zone === "left" || zone === "right" ? box.width / 2 : box.width,
      zone === "top" || zone === "bottom" ? box.height / 2 : box.height,
    );
    return drop(withRoot(moveTile(root, id, target, zone)), area);
  }

  // The drop zone of the running drag; null while there is none under the pointer.
  let preview = $state<DOMRect | null>(null);
  let dragging = $state(false);

  function drag(event: PointerEvent, id: string): void {
    if (!movable) {
      return;
    }
    followDrag(event, {
      move: (x, y) => {
        dragging = true;
        preview = dropAt(x, y, id)?.area ?? null;
      },
      drop: (x, y) => {
        const drop = dropAt(x, y, id);
        if (drop !== null) {
          void moved(id, drop.next);
        }
      },
      end: () => {
        dragging = false;
        preview = null;
      },
    });
  }

  let tabMenu = $state<ReturnType<typeof Menu> | undefined>(undefined);

  // The elements the places of the tree take their shown tile into, by the tile's id.
  const slots = new SvelteMap<string, HTMLElement>();

  const places: PlaceOps = {
    slot: (id) => (element) => {
      untrack(() => slots.set(id, element));
      return () =>
        untrack(() => {
          if (slots.get(id) === element) {
            slots.delete(id);
          }
        });
    },
    title: tileTitle,
    show,
    close,
    drag,
    menu: (event, id) => {
      const items = movesFor(id);
      if (items.length > 0) {
        event.preventDefault();
        void tabMenu?.show({ x: event.clientX, y: event.clientY }, items, event.currentTarget as HTMLElement);
      }
    },
  };

  // A tile is mounted once, in the list below the grid, and its element moved into its place: it stays mounted, with
  // all it holds, wherever it goes.
  const park =
    (id: string): Attachment<HTMLElement> =>
    (holder) => {
      const slot = slots.get(id);
      if (slot !== undefined && holder.parentElement !== slot) {
        slot.appendChild(holder);
      }
    };
  const release: Attachment<HTMLElement> = (holder) => () => holder.remove();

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

  // What each tile gives for a picture; read only when one is saved.
  const pictures = new Map<string, () => TilePicture | null>();

  /** Saves one picture of all tiles of the tab in sight. */
  async function savePicture(): Promise<void> {
    const read = (): TilePicture[] => placed.flatMap((tile) => pictures.get(tile.id)?.() ?? []);
    const shown = read();
    const blob = shown.length === 0 ? null : await pictureBlob(read, client.server);
    if (blob === null) {
      notice = "There is no data to save yet.";
      return;
    }
    downloadBlob(blob, exportFileName(shown[0].device, "tab", shown[0].frame.header.time, "png"));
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

  /** Alt+1 … 9 focuses a tile, Alt+M maximizes or restores the focused one, Alt+R runs or stops and Alt+S starts a single sweep. */
  function onKeydown(event: KeyboardEvent): void {
    if (!event.altKey) {
      return;
    }
    const key = event.key.toLowerCase();
    const side = ({ ArrowLeft: "left", ArrowRight: "right", ArrowUp: "top", ArrowDown: "bottom" } as const)[event.key as "ArrowLeft"];
    if (event.shiftKey && side !== undefined) {
      // Before the focused plot, which takes the arrows for its markers.
      event.preventDefault();
      event.stopPropagation();
      if (movable && tab !== undefined && focused !== undefined) {
        void moved(focused.id, withRoot(sideways(tab.root, focused.id, side)));
      }
      return;
    }
    if (key === "g" && focused !== undefined) {
      event.preventDefault();
      document.querySelector<HTMLElement>(`[data-tile-id="${focused.id}"] [data-drag]`)?.click();
      return;
    }
    if ((key === "r" || key === "s") && focusSession !== null) {
      if (key === "r") {
        void focusSession.setContinuous(focusSession.continuous !== true);
      } else {
        void focusSession.runSingle();
      }
      event.preventDefault();
      return;
    }
    if (/^[1-9]$/.test(event.key) && placed[Number(event.key) - 1] !== undefined) {
      focusId = placed[Number(event.key) - 1].id;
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

<svelte:window onkeydowncapture={onKeydown} />

{#if !listed}
  <p>Reading the open devices…</p>
{:else if routeKey === null || (routeId === null && !entered)}
  <TabBar titles={tabTitles(workspace, devices)} active={-1} onSelect={(index) => { selectTab(index); entered = true; }}>
    <SettingsMenu {schemeChoice} {onScheme} />
  </TabBar>
  <div class="not-open">
    <h2>{seenNames[routeKey ?? ""] ?? deviceId} is not open</h2>
    {#if routeKey === null}
      <p role="status">The server has no open device with this id. Open it from the list of devices.</p>
    {:else}
      <button class="primary" disabled={opening} onclick={() => routeKey !== null && openRoute(routeKey)}>{opening ? "Opening…" : "Open"}</button>
      {#if refusal !== null}
        <p role="alert">{refusal}</p>
      {/if}
    {/if}
  </div>
{:else}
<div class="device-screen" class:dragging>
  <TabBar titles={workspace.tabs.map((_, index) => titleOf(index))} active={workspace.active} onSelect={selectTab} onClose={closeTab} onAdd={newTab} canAdd={focusSchema !== null}>
    {#if notice !== null}
      <span class="notice" role="status" title={notice}>{notice}</span>
    {/if}
    <Popup label="Layout" text="Layout ▾">
      {#snippet children(close)}
        {@const ready = focusSchema !== null && offersOf(focusSchema).length > 0}
        <h3>Presets</h3>
        {#each presets as preset (preset.id)}
          <button aria-label={`Preset ${preset.label}`} disabled={!ready} onclick={() => { close(); usePreset(preset.id); }}>{preset.label}</button>
        {/each}
        <hr />
        <button onclick={() => { close(); saveDefault(); }} disabled={!ready || kind === null} title="Keep this layout for devices of kind {kind ?? ''}">Save as default for this kind</button>
        <button onclick={() => { close(); reset(); }} disabled={!ready || kind === null} title="Back to the default of this kind">Reset</button>
        <hr />
        <button onclick={() => { close(); void savePicture(); }} disabled={!ready} title="All plots of this tab in one PNG, with their settings">Save picture of the tab</button>
      {/snippet}
    </Popup>
    <SettingsMenu {schemeChoice} {onScheme} onExport={exportLayout} onImport={importLayout} />
  </TabBar>
  <div class="work-area" bind:this={workArea} bind:clientWidth={workWidth}>
    {#if prefs.open}
      <div class="rail-box" style:width="{railWidth}px">
        <Rail
          {tiles}
          {devices}
          focusedAddress={focused?.device ?? null}
          focusedStream={focused?.stream ?? ""}
          {client}
          onOpened={() => void listDevices()}
          folds={prefs.folds}
          onFold={(address, folded) => setPrefs({ folds: { ...prefs.folds, [address]: folded } })}
          onClose={() => setPrefs({ open: false })}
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
    {:else}
      <div class="strip">
        <button class="quiet" aria-label="Show the device rail" title="Show the device panel" onclick={() => setPrefs({ open: true })}>»</button>
      </div>
    {/if}
    <div class="plot-zone">
      <div class="grid-scroll">
        {#if tab === undefined}
          <p>Waiting for the device schema…</p>
        {:else}
          <div class="grid" style:min-width="{least.width}px" style:min-height="{least.height}px">
            {#if shown !== null}
              <Tree node={shown} {places} onResize={resize} />
            {:else}
              {#key workspace.active}
                <Tree node={tab.root} {places} onResize={resize} />
              {/key}
            {/if}
          </div>
          <div class="pool">
            {#each mounted as tile (`${tile.id}|${tile.device}|${idOf(devices, tile.device)}`)}
              {@const ops = opsFor(tile.id)}
              <div>
                <div class="holder" {@attach release} {@attach park(tile.id)}>
                  {#if ops.sessionId === null}
                    <TileClosed {tile} {ops} />
                  {:else}
                    <Tile {tile} {scheme} {ops} sessionId={ops.sessionId} color={colorOf(tile.device)} />
                  {/if}
                </div>
              </div>
            {/each}
          </div>
        {/if}
      </div>
    </div>
  </div>
</div>
{/if}

<Menu bind:this={tabMenu} label="Tile actions" />
{#if preview !== null}
  <div class="drop-zone" data-testid="drop-zone" style:left="{preview.x}px" style:top="{preview.y}px" style:width="{preview.width}px" style:height="{preview.height}px"></div>
{/if}

<style>
  /* Holds each tile until the grid has its place. */
  .pool {
    display: none;
  }
  .holder {
    flex: 1;
    min-width: 0;
    min-height: 0;
    display: flex;
  }
  .drop-zone {
    position: fixed;
    z-index: 90;
    pointer-events: none;
    background: color-mix(in srgb, var(--accent) 25%, transparent);
    border: 2px solid var(--accent);
    border-radius: var(--radius);
  }
  .device-screen {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
    overflow: hidden;
  }
  .not-open {
    margin: 15vh auto 0;
    text-align: center;
  }
  .device-screen.dragging,
  .device-screen.dragging :global(*) {
    cursor: grabbing;
  }
  .work-area {
    flex: 1;
    min-height: 0;
    display: flex;
  }
  .rail-box {
    display: flex;
    flex: none;
    min-height: 0;
  }
  .strip {
    display: flex;
    flex-direction: column;
    align-items: center;
    gap: var(--pad);
    flex: none;
    width: 32px;
    padding-top: var(--gap);
    background: var(--surface);
    border-right: var(--border-w) solid var(--border);
  }
  .strip button {
    padding: 2px 6px;
  }
  .plot-zone {
    flex: 1;
    display: flex;
    flex-direction: column;
    min-height: 0;
    min-width: 0;
    overflow: hidden;
    padding: var(--pad);
  }
  .notice {
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    color: var(--text-dim);
    font-size: var(--t-s);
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
