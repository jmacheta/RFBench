/** Every tree operation returns a new tree or the same one; none changes its argument. */

import type { JsonValue } from "./panel";

/** `parseWorkspace` refuses a newer one. */
export const layout_version = 3;

export type Direction = "row" | "col";

/** `device` is an address, which outlives a server run; the session id is resolved at display. */
export interface Tile {
  t: "tile";
  id: string;
  device: string;
  stream: string;
  view: string;
  settings: Record<string, JsonValue>;
}

/** One place of the grid with the tile at `shown` drawn; never fewer than two tiles. */
export interface Group {
  t: "group";
  tiles: Tile[];
  shown: number;
}

type Place = Tile | Group;

/** Only the ratios of the sizes count. */
export interface Split {
  t: "split";
  dir: Direction;
  kids: LayoutNode[];
  sizes: number[];
}

export type LayoutNode = Place | Split;

/** An empty name shows the devices' names. */
export interface Layout {
  name: string;
  root: LayoutNode;
  shown?: Record<string, string>; // device address → what it offered when the tree was last laid out for it
  modes?: Record<string, LayoutNode>; // the tree as arranged for an earlier offer of a device, by `modeKey`
}

export interface Workspace {
  version: number;
  tabs: Layout[];
  active: number;
  defaults: Record<string, LayoutNode>;
}

/** CSS pixels */
export const tile_min = { width: 220, height: 150 };
export const divider_size = 6;
export const strip_height = 26;

let counter = 0;

/** The random part keeps it unique across reloads. */
function newTileId(): string {
  counter += 1;
  return `t${Math.random().toString(36).slice(2, 8)}${counter}`;
}

/** `stream` is empty when the device offers none. */
export function makeTile(device: string, stream: string, view: string, settings: Record<string, JsonValue> = {}): Tile {
  return { t: "tile", id: newTileId(), device, stream, view, settings };
}

/** Without sizes the children are equal. */
export function makeSplit(dir: Direction, kids: LayoutNode[], sizes?: number[]): Split {
  return { t: "split", dir, kids, sizes: sizes ?? kids.map(() => 1) };
}

function spliced<T>(list: T[], at: number, count: number, ...added: T[]): T[] {
  return [...list.slice(0, at), ...added, ...list.slice(at + count)];
}

function makePlace(tiles: Tile[], shown: number): Place {
  return tiles.length === 1 ? tiles[0] : { t: "group", tiles, shown: Math.max(0, Math.min(shown, tiles.length - 1)) };
}

/** in reading order */
export function placesOf(node: LayoutNode): Place[] {
  return node.t === "split" ? node.kids.flatMap(placesOf) : [node];
}

export function shownOf(place: Place): Tile {
  return place.t === "tile" ? place : place.tiles[place.shown];
}

function holds(node: LayoutNode, id: string): boolean {
  return node.t === "tile" ? node.id === id : node.t === "group" && node.tiles.some((tile) => tile.id === id);
}

/** in reading order, those a group hides included */
export function tilesOf(node: LayoutNode): Tile[] {
  return placesOf(node).flatMap((place) => (place.t === "tile" ? [place] : place.tiles));
}

function mapPlaces(node: LayoutNode, change: (place: Place) => LayoutNode): LayoutNode {
  return node.t === "split" ? { ...node, kids: node.kids.map((kid) => mapPlaces(kid, change)) } : change(node);
}

/** A parent that already lays out in that direction takes the new tile as one more child, at half the place's share. */
export function splitTile(root: LayoutNode, id: string, dir: Direction, fresh: Tile, before = false): LayoutNode {
  if (root.t !== "split") {
    return holds(root, id) ? makeSplit(dir, before ? [fresh, root] : [root, fresh]) : root;
  }
  const at = root.kids.findIndex((kid) => holds(kid, id));
  if (at >= 0 && root.dir === dir) {
    const half = root.sizes[at] / 2;
    const kids = [...root.kids];
    const sizes = [...root.sizes];
    kids.splice(before ? at : at + 1, 0, fresh);
    sizes.splice(at, 1, half, half);
    return { ...root, kids, sizes };
  }
  return { ...root, kids: root.kids.map((kid) => splitTile(kid, id, dir, fresh, before)) };
}

/** The last tile of a tree cannot be closed; closing a group's shown one shows its neighbour. */
export function closeTile(root: LayoutNode, id: string): LayoutNode {
  if (root.t === "tile") {
    return root;
  }
  if (root.t === "group") {
    const at = root.tiles.findIndex((tile) => tile.id === id);
    return at < 0 ? root : makePlace(spliced(root.tiles, at, 1), at < root.shown ? root.shown - 1 : root.shown);
  }
  const kept = root.kids.flatMap((kid, index) => (kid.t === "tile" && kid.id === id ? [] : [{ kid, size: root.sizes[index] }]));
  const kids = kept.map((entry) => closeTile(entry.kid, id));
  if (kids.length === 1) {
    return kids[0];
  }
  return { ...root, kids, sizes: kept.map((entry) => entry.size) };
}

/** A group holds tiles only, so there the subtree's tiles take its place. */
export function replaceTile(root: LayoutNode, id: string, node: LayoutNode): LayoutNode {
  return mapPlaces(root, (place) => {
    if (!holds(place, id)) {
      return place;
    }
    return place.t === "tile" ? node : makePlace(spliced(place.tiles, place.tiles.findIndex((tile) => tile.id === id), 1, ...tilesOf(node)), place.shown);
  });
}

export function updateTile(root: LayoutNode, id: string, patch: Partial<Omit<Tile, "t" | "id">>): LayoutNode {
  const set = (tile: Tile): Tile => (tile.id === id ? { ...tile, ...patch } : tile);
  return mapPlaces(root, (place) => (place.t === "tile" ? set(place) : { ...place, tiles: place.tiles.map(set) }));
}

export function showTile(root: LayoutNode, id: string): LayoutNode {
  return mapPlaces(root, (place) => (place.t === "group" && holds(place, id) ? { ...place, shown: place.tiles.findIndex((tile) => tile.id === id) } : place));
}

/** The group keeps showing the tile it showed. */
export function reorderTile(root: LayoutNode, id: string, index: number): LayoutNode {
  return mapPlaces(root, (place) => {
    if (place.t !== "group" || !holds(place, id)) {
      return place;
    }
    const from = place.tiles.findIndex((tile) => tile.id === id);
    const to = Math.max(0, Math.min(index, place.tiles.length - 1));
    if (from === to) {
      return place;
    }
    const tiles = spliced(spliced(place.tiles, from, 1), to, 0, place.tiles[from]);
    return { ...place, tiles, shown: tiles.indexOf(place.tiles[place.shown]) };
  });
}

export type Side = "left" | "right" | "top" | "bottom";

export type Zone = Side | "middle";

/** `x` and `y` are fractions of the place; the middle is its middle half each way. */
export function zoneAt(x: number, y: number): Zone {
  if (Math.abs(x - 0.5) < 0.25 && Math.abs(y - 0.5) < 0.25) {
    return "middle";
  }
  return Math.abs(x - 0.5) > Math.abs(y - 0.5) ? (x < 0.5 ? "left" : "right") : y < 0.5 ? "top" : "bottom";
}

function dockTile(root: LayoutNode, tile: Tile, side: Side): LayoutNode {
  const dir: Direction = side === "left" || side === "right" ? "row" : "col";
  const first = side === "left" || side === "top";
  if (root.t === "split" && root.dir === dir) {
    const share = root.sizes.reduce((sum, size) => sum + size, 0) / root.sizes.length;
    return { ...root, kids: first ? [tile, ...root.kids] : [...root.kids, tile], sizes: first ? [share, ...root.sizes] : [...root.sizes, share] };
  }
  return makeSplit(dir, first ? [tile, root] : [root, tile]);
}

/** Without sizes and shown tiles: two trees that read the same look the same. */
function shapeOf(node: LayoutNode): string {
  if (node.t === "split") {
    return `${node.dir}(${node.kids.map(shapeOf).join(" ")})`;
  }
  return node.t === "tile" ? node.id : `[${node.tiles.map((tile) => tile.id).join(" ")}]`;
}

/** A null target is the whole tree and takes a side only; a move that changes nothing returns `root` itself. */
export function moveTile(root: LayoutNode, id: string, target: string | null, zone: Zone): LayoutNode {
  const tile = tilesOf(root).find((candidate) => candidate.id === id);
  const from = placesOf(root).find((place) => holds(place, id));
  if (tile === undefined || from === undefined || tilesOf(root).length < 2) {
    return root;
  }
  let to = target;
  if (to !== null && holds(from, to)) {
    // Onto its own place: there is nothing to join, and a side takes it out of the group.
    const other = tilesOf(from).find((candidate) => candidate.id !== id);
    if (zone === "middle" || other === undefined) {
      return root;
    }
    to = other.id;
  }
  const without = closeTile(root, id);
  let next: LayoutNode;
  if (zone === "middle") {
    next = mapPlaces(without, (place) => (to !== null && holds(place, to) ? makePlace([...tilesOf(place), tile], tilesOf(place).length) : place));
  } else if (to === null) {
    next = dockTile(without, tile, zone);
  } else {
    next = splitTile(without, to, zone === "left" || zone === "right" ? "row" : "col", tile, zone === "left" || zone === "top");
  }
  return shapeOf(next) === shapeOf(root) ? root : next;
}

/** in the unit square, from the weights alone */
interface Area {
  id: string;
  left: number;
  top: number;
  right: number;
  bottom: number;
  place: Place;
}

function areasOf(node: LayoutNode, left = 0, top = 0, right = 1, bottom = 1): Area[] {
  if (node.t !== "split") {
    return [{ id: shownOf(node).id, left, top, right, bottom, place: node }];
  }
  const total = node.sizes.reduce((sum, size) => sum + size, 0);
  let at = 0;
  return node.kids.flatMap((kid, index) => {
    const start = at;
    at += node.sizes[index] / total;
    return node.dir === "row"
      ? areasOf(kid, left + start * (right - left), top, left + at * (right - left), bottom)
      : areasOf(kid, left, top + start * (bottom - top), right, top + at * (bottom - top));
  });
}

/** The one with the longest common edge; null at the edge of the tree. */
export function neighbourOf(root: LayoutNode, id: string, side: Side): string | null {
  const areas = areasOf(root);
  const own = areas.find((area) => holds(area.place, id));
  if (own === undefined) {
    return null;
  }
  const across = side === "left" || side === "right";
  const touches = { left: (other: Area) => other.right - own.left, right: (other: Area) => other.left - own.right, top: (other: Area) => other.bottom - own.top, bottom: (other: Area) => other.top - own.bottom }[side];
  const overlap = (other: Area): number => (across ? Math.min(own.bottom, other.bottom) - Math.max(own.top, other.top) : Math.min(own.right, other.right) - Math.max(own.left, other.left));
  let best: Area | null = null;
  for (const other of areas) {
    if (Math.abs(touches(other)) < 1e-9 && overlap(other) > 1e-9 && (best === null || overlap(other) > overlap(best))) {
      best = other;
    }
  }
  return best?.id ?? null;
}

/** `delta` and the minimums are fractions of the split's size; a move past a minimum is cut back to it. */
export function resizeSizes(sizes: number[], index: number, delta: number, min: number, minAfter = min): number[] {
  const total = sizes.reduce((sum, size) => sum + size, 0);
  const pair = sizes[index] + sizes[index + 1];
  const floor = min * total;
  const ceiling = pair - minAfter * total;
  if (ceiling < floor) {
    return sizes;
  }
  const before = Math.min(ceiling, Math.max(floor, sizes[index] + delta * total));
  const next = [...sizes];
  next[index] = before;
  next[index + 1] = pair - before;
  return next;
}

/** Equal when the setting holds none or another number of parts. */
export function partSizes(setting: JsonValue | undefined, count: number): number[] {
  const fits = Array.isArray(setting) && setting.length === count && setting.every((size) => typeof size === "number" && size > 0);
  return fits ? (setting as number[]) : Array.from({ length: count }, () => 1);
}

/** `path` holds the child indexes from the root. */
export function setSizes(root: LayoutNode, path: number[], sizes: number[]): LayoutNode {
  if (path.length === 0) {
    return root.t === "split" ? { ...root, sizes } : root;
  }
  if (root.t !== "split") {
    return root;
  }
  const [first, ...rest] = path;
  return { ...root, kids: root.kids.map((kid, index) => (index === first ? setSizes(kid, rest, sizes) : kid)) };
}

/** CSS pixels; a group adds its tab strip. */
export function minSize(node: LayoutNode): { width: number; height: number } {
  if (node.t !== "split") {
    return node.t === "tile" ? { ...tile_min } : { width: tile_min.width, height: tile_min.height + strip_height };
  }
  const kids = node.kids.map(minSize);
  const gaps = (node.kids.length - 1) * divider_size;
  if (node.dir === "row") {
    return { width: kids.reduce((sum, kid) => sum + kid.width, 0) + gaps, height: Math.max(...kids.map((kid) => kid.height)) };
  }
  return { width: Math.max(...kids.map((kid) => kid.width)), height: kids.reduce((sum, kid) => sum + kid.height, 0) + gaps };
}

export interface Offer {
  stream: string;
  view: string;
}

export interface Preset {
  id: string;
  label: string;
  tiles: number;
}

export const presets: Preset[] = [
  { id: "1", label: "1", tiles: 1 },
  { id: "2h", label: "2 side by side", tiles: 2 },
  { id: "2v", label: "2 stacked", tiles: 2 },
  { id: "1+2", label: "1+2", tiles: 3 },
  { id: "2x2", label: "2×2", tiles: 4 },
];

/** The offers repeat from the start when the preset has more tiles than the device has offers. */
export function applyPreset(id: string, device: string, offered: Offer[]): LayoutNode {
  // They show nothing until a measurement or a marker is there: no preset puts them in a tile on its own.
  const offers = offered.filter((offer) => !["phase_noise", "trend", "vna_trend"].includes(offer.view));
  const pick = (index: number): Tile => {
    const offer = offers.length === 0 ? { stream: "", view: "" } : offers[index % offers.length];
    return makeTile(device, offer.stream, offer.view);
  };
  switch (id) {
    case "2h":
      return makeSplit("row", [pick(0), pick(1)]);
    case "2v":
      return makeSplit("col", [pick(0), pick(1)], [1.5, 1]);
    case "1+2":
      return makeSplit("row", [pick(0), makeSplit("col", [pick(1), pick(2)])], [1.4, 1]);
    case "2x2":
      return makeSplit("col", [makeSplit("row", [pick(0), pick(1)]), makeSplit("row", [pick(2), pick(3)])]);
    default:
      return pick(0);
  }
}

/** So a saved default can be used for many tabs. */
export function freshIds(node: LayoutNode): LayoutNode {
  const fresh = (tile: Tile): Tile => ({ ...tile, id: newTileId(), settings: { ...tile.settings } });
  if (node.t === "split") {
    return { ...node, kids: node.kids.map(freshIds), sizes: [...node.sizes] };
  }
  return node.t === "tile" ? fresh(node) : { ...node, tiles: node.tiles.map(fresh) };
}

/** A tile keeps its view when the device's schema accepts it. */
export function retarget(node: LayoutNode, device: string, offers: Offer[]): LayoutNode {
  let next = 0;
  const go = (current: LayoutNode): LayoutNode => {
    if (current.t === "split") {
      return { ...current, kids: current.kids.map(go) };
    }
    if (current.t === "group") {
      return { ...current, tiles: current.tiles.map((tile) => go(tile) as Tile) };
    }
    const same = offers.find((offer) => offer.stream === current.stream && offer.view === current.view);
    const offer = same ?? (offers.length === 0 ? { stream: "", view: "" } : offers[next++ % offers.length]);
    return { ...current, device, stream: offer.stream, view: offer.view };
  };
  return go(node);
}

export function tabTitle(layout: Layout, nameOf: (device: string) => string): string {
  if (layout.name !== "") {
    return layout.name;
  }
  return [...new Set(tilesOf(layout.root).map((tile) => nameOf(tile.device)))].join(" + ");
}

export function emptyWorkspace(): Workspace {
  return { version: layout_version, tabs: [], active: 0, defaults: {} };
}

/** The same workspace when there is no tab or the root is the one it has. */
export function withRoot(ws: Workspace, root: LayoutNode): Workspace {
  const tab = ws.tabs[ws.active] as Layout | undefined;
  return tab === undefined || root === tab.root ? ws : { ...ws, tabs: ws.tabs.map((entry, index) => (index === ws.active ? { ...entry, root } : entry)) };
}

/** The last tab stays. */
export function closeTab(ws: Workspace, index: number): Workspace {
  if (ws.tabs.length < 2) {
    return ws;
  }
  const tabs = ws.tabs.filter((_, at) => at !== index);
  return { ...ws, tabs, active: Math.min(index <= ws.active ? Math.max(0, ws.active - 1) : ws.active, tabs.length - 1) };
}

/** Without the tabs that show nothing of this device: it has nothing to plot. */
export function dropBlankTabs(ws: Workspace, device: string): Workspace {
  const tabs = ws.tabs.filter((entry) => !tilesOf(entry.root).every((tile) => tile.device === device && tile.stream === ""));
  return tabs.length === ws.tabs.length ? ws : { ...ws, tabs, active: Math.max(0, Math.min(ws.active, tabs.length - 1)) };
}

export function addTab(ws: Workspace, root: LayoutNode): Workspace {
  return { ...ws, tabs: [...ws.tabs, { name: "", root }], active: ws.tabs.length };
}

/** Only as a new column on the right; the only tile of a tab stays. */
export function moveToTab(ws: Workspace, id: string, to: number): Workspace {
  const source = ws.tabs[ws.active];
  const tiles = source === undefined ? [] : tilesOf(source.root);
  const tile = tiles.find((candidate) => candidate.id === id);
  if (tile === undefined || tiles.length < 2 || to === ws.active || ws.tabs[to] === undefined) {
    return ws;
  }
  const tabs = ws.tabs.map((tab, index) => {
    if (index === ws.active) {
      return { ...tab, root: closeTile(tab.root, id) };
    }
    return index === to ? { ...tab, root: dockTile(tab.root, tile, "right") } : tab;
  });
  return { ...ws, tabs, active: to };
}

/** null when none does */
function onlyOf(root: LayoutNode, device: string): LayoutNode | null {
  const all = tilesOf(root);
  return all.some((tile) => tile.device === device) ? all.filter((tile) => tile.device !== device).reduce((tree, tile) => closeTile(tree, tile.id), root) : null;
}

function swapDevice(root: LayoutNode, device: string, saved: LayoutNode | undefined, start: () => LayoutNode): LayoutNode {
  const others = tilesOf(root).filter((tile) => tile.device !== device);
  if (saved !== undefined && others.length > 0) {
    // With the same other tiles as then, the whole arrangement comes back, holding the other tiles as they are now.
    const then = tilesOf(saved).filter((tile) => tile.device !== device);
    if (then.length === others.length && then.every((tile, at) => tile.device === others[at].device)) {
      return then.reduce((tree, tile, at) => replaceTile(tree, tile.id, others[at]), saved);
    }
  }
  const mine = (saved === undefined ? null : onlyOf(saved, device)) ?? start();
  if (others.length === 0) {
    return mine;
  }
  const [first, ...rest] = tilesOf(root).filter((tile) => tile.device === device);
  return replaceTile(rest.reduce((tree, tile) => closeTile(tree, tile.id), root), first.id, mine);
}

/** The tab keeps its tree for the old offer and gets back the one last arranged for the new. */
export function followMode(layout: Layout, device: string, offers: Offer[], start: () => LayoutNode): Layout | null {
  const before = layout.shown?.[device];
  const now = offers.map((offer) => `${offer.stream}|${offer.view}`).join(",");
  const mine = tilesOf(layout.root).filter((tile) => tile.device === device);
  if (before === now || mine.length === 0) {
    return null;
  }
  const shown = { ...layout.shown, [device]: now };
  // A tab with no record holds a tree of another mode when several tiles show nothing the device offers.
  const foreign = mine.length > 1 && !mine.some((tile) => offers.some((offer) => offer.stream === tile.stream && offer.view === tile.view));
  if (before === undefined && !foreign) {
    return { ...layout, shown };
  }
  const modes = before === undefined ? layout.modes : { ...layout.modes, [`${device}\n${before}`]: layout.root };
  return { ...layout, shown, modes, root: swapDevice(layout.root, device, modes?.[`${device}\n${now}`], start) };
}

/** −1 when no tab shows it */
export function tabShowing(ws: Workspace, device: string): number {
  return ws.tabs.findIndex((tab) => tilesOf(tab.root).some((tile) => tile.device === device));
}

export function serialiseWorkspace(ws: Workspace): string {
  return JSON.stringify({ ...ws, version: layout_version });
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

function readNode(raw: unknown): LayoutNode | null {
  if (!isRecord(raw)) {
    return null;
  }
  if (raw.t === "group" && Array.isArray(raw.tiles)) {
    const tiles = raw.tiles.map(readNode);
    if (tiles.length === 0 || !tiles.every((tile): tile is Tile => tile?.t === "tile")) {
      return null;
    }
    return makePlace(tiles, typeof raw.shown === "number" && Number.isInteger(raw.shown) ? raw.shown : 0);
  }
  if (raw.t === "tile") {
    if (typeof raw.device !== "string" || typeof raw.stream !== "string" || typeof raw.view !== "string") {
      return null;
    }
    return makeTile(raw.device, raw.stream, raw.view, isRecord(raw.settings) ? (raw.settings as Record<string, JsonValue>) : {});
  }
  if (raw.t === "split" && (raw.dir === "row" || raw.dir === "col") && Array.isArray(raw.kids) && raw.kids.length > 0) {
    const kids = raw.kids.map(readNode);
    if (kids.includes(null)) {
      return null;
    }
    const given = Array.isArray(raw.sizes) ? raw.sizes : [];
    const sizes = given.length === kids.length && given.every((size) => typeof size === "number" && Number.isFinite(size) && size > 0) ? (given as number[]) : kids.map(() => 1);
    return makeSplit(raw.dir, kids as LayoutNode[], sizes);
  }
  return null;
}

/** Version 1 named a device by a session id, which a later run may give to another device: its tabs are dropped. */
const migrations: Record<number, (raw: Record<string, unknown>) => Record<string, unknown>> = {
  1: (raw) => ({ ...raw, tabs: [], active: 0 }),
  2: (raw) => raw, // version 3 adds groups
};

/** A tab or default whose tree is invalid is dropped; null for text that is no workspace or a newer one. */
export function parseWorkspace(text: string): Workspace | null {
  let raw: unknown;
  try {
    raw = JSON.parse(text);
  } catch {
    return null;
  }
  if (!isRecord(raw) || typeof raw.version !== "number" || !Number.isInteger(raw.version) || raw.version > layout_version || raw.version < 1) {
    return null;
  }
  let current: Record<string, unknown> = raw;
  for (let version = raw.version; version < layout_version; ++version) {
    current = migrations[version](current);
  }
  const tabs: Layout[] = [];
  const texts = (value: unknown): value is Record<string, string> => isRecord(value) && Object.values(value).every((entry) => typeof entry === "string");
  for (const tab of Array.isArray(current.tabs) ? current.tabs : []) {
    const root = isRecord(tab) ? readNode(tab.root) : null;
    if (root !== null) {
      const { name, shown, modes } = tab as Record<string, unknown>;
      const layout: Layout = { name: typeof name === "string" ? name : "", root };
      if (texts(shown)) {
        layout.shown = shown;
      }
      for (const [key, tree] of Object.entries(isRecord(modes) ? modes : {})) {
        const saved = readNode(tree);
        if (saved !== null) {
          layout.modes = { ...layout.modes, [key]: saved };
        }
      }
      tabs.push(layout);
    }
  }
  const defaults: Record<string, LayoutNode> = {};
  for (const [kind, tree] of Object.entries(isRecord(current.defaults) ? current.defaults : {})) {
    const root = readNode(tree);
    if (root !== null) {
      defaults[kind] = root;
    }
  }
  const active = typeof current.active === "number" && current.active >= 0 && current.active < tabs.length ? current.active : 0;
  return { version: layout_version, tabs, active, defaults };
}
