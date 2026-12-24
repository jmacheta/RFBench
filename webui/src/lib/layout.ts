/**
 * The layout model: a split tree of places — a tile (one view of one stream of one device) or a group of tiles of which
 * one is shown — tabs of layouts, the presets, the pure tree operations and the versioned JSON form kept in localStorage and in the export file. No Svelte;
 * every operation returns a new tree and leaves its input alone.
 */

import type { JsonValue } from "./panel";

/** The version of the JSON form; `parseWorkspace` refuses a newer one. */
export const layout_version = 3;

/** The direction a split lays its children out in: `row` side by side, `col` stacked. */
export type Direction = "row" | "col";

/**
 * One tile: the device, the stream, the view id of the view registry and that view's own settings. `device` is the
 * device's address (its key in `devices.list`), which outlives a server run; the session id is only resolved at display.
 */
export interface Tile {
  t: "tile";
  id: string;
  device: string;
  stream: string;
  view: string;
  settings: Record<string, JsonValue>;
}

/** A group: several tiles in one place of the grid, the one at `shown` drawn; never fewer than two. */
export interface Group {
  t: "group";
  tiles: Tile[];
  shown: number;
}

/** What a place of the grid holds. */
export type Place = Tile | Group;

/** A split: the children and their relative sizes (weights; only the ratios count). */
export interface Split {
  t: "split";
  dir: Direction;
  kids: LayoutNode[];
  sizes: number[];
}

/** A node of the tree. */
export type LayoutNode = Place | Split;

/** One tab: a name (empty: named after its devices) and the tree. */
export interface Layout {
  name: string;
  root: LayoutNode;
  shown?: Record<string, string>; // device address → what it offered when the tree was last laid out for it
  modes?: Record<string, LayoutNode>; // the tree as arranged for an earlier offer of a device, by `modeKey`
}

/** Everything kept in the browser: the tabs, the active one and the saved default tree per device kind. */
export interface Workspace {
  version: number;
  tabs: Layout[];
  active: number;
  defaults: Record<string, LayoutNode>;
}

/** The smallest a tile may be, in CSS pixels, and the divider's thickness. */
export const tile_min = { width: 220, height: 150 };
export const divider_size = 6;
/** The height of a group's tab strip. */
export const strip_height = 26;

let counter = 0;

/**
 * A tile id that is unique within the page and, with the random part, across reloads.
 *
 * @return the id
 */
export function newTileId(): string {
  counter += 1;
  return `t${Math.random().toString(36).slice(2, 8)}${counter}`;
}

/**
 * Builds a tile.
 *
 * @param device the device address
 * @param stream the stream id; empty when the device offers none
 * @param view the view id
 * @param settings the view's settings
 *
 * @return the tile with a fresh id
 */
export function makeTile(device: string, stream: string, view: string, settings: Record<string, JsonValue> = {}): Tile {
  return { t: "tile", id: newTileId(), device, stream, view, settings };
}

/**
 * Builds a split; without sizes the children are equal.
 *
 * @param dir the direction
 * @param kids the children
 * @param sizes the weights, one per child
 *
 * @return the split
 */
export function makeSplit(dir: Direction, kids: LayoutNode[], sizes?: number[]): Split {
  return { t: "split", dir, kids, sizes: sizes ?? kids.map(() => 1) };
}

/** A copy of a list with `count` entries from `at` replaced by `added`. */
function spliced<T>(list: T[], at: number, count: number, ...added: T[]): T[] {
  return [...list.slice(0, at), ...added, ...list.slice(at + count)];
}

/**
 * The place of one tile or group: the tiles given, the one at `shown` drawn. One tile is a plain tile.
 */
function makePlace(tiles: Tile[], shown: number): Place {
  return tiles.length === 1 ? tiles[0] : { t: "group", tiles, shown: Math.max(0, Math.min(shown, tiles.length - 1)) };
}

/** The places of a tree in reading order. */
export function placesOf(node: LayoutNode): Place[] {
  return node.t === "split" ? node.kids.flatMap(placesOf) : [node];
}

/** The tile a place draws. */
export function shownOf(place: Place): Tile {
  return place.t === "tile" ? place : place.tiles[place.shown];
}

/** Whether a node is the place of a tile: that tile, or a group that holds it. */
function holds(node: LayoutNode, id: string): boolean {
  return node.t === "tile" ? node.id === id : node.t === "group" && node.tiles.some((tile) => tile.id === id);
}

/**
 * The tiles of a tree in reading order, those a group hides included.
 *
 * @param node the tree
 *
 * @return its tiles
 */
export function tilesOf(node: LayoutNode): Tile[] {
  return placesOf(node).flatMap((place) => (place.t === "tile" ? [place] : place.tiles));
}

/** The tree with every place replaced by what `change` makes of it. */
function mapPlaces(node: LayoutNode, change: (place: Place) => LayoutNode): LayoutNode {
  return node.t === "split" ? { ...node, kids: node.kids.map((kid) => mapPlaces(kid, change)) } : change(node);
}

/**
 * Splits the place of a tile: `fresh` goes after it (before it with `before`) in the given direction. A parent that
 * already lays out in that direction takes the new tile as one more child and the place's share is halved; otherwise the
 * place becomes a split of the two.
 *
 * @param root the tree
 * @param id a tile of the place to split
 * @param dir the direction of the split
 * @param fresh the new tile
 * @param before whether the new tile comes first
 *
 * @return the new tree
 */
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

/**
 * Closes a tile. A group or split left with one child is replaced by that child; the last tile of a tree cannot be
 * closed. A group keeps showing its tile; closing the shown one shows its neighbour.
 *
 * @param root the tree
 * @param id the id of the tile to close
 *
 * @return the new tree
 */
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

/**
 * Replaces a tile with a subtree. In a group the subtree's tiles take its place, for a group holds tiles only.
 *
 * @param root the tree
 * @param id the id of the tile to replace
 * @param node the subtree that takes its place
 *
 * @return the new tree
 */
export function replaceTile(root: LayoutNode, id: string, node: LayoutNode): LayoutNode {
  return mapPlaces(root, (place) => {
    if (!holds(place, id)) {
      return place;
    }
    return place.t === "tile" ? node : makePlace(spliced(place.tiles, place.tiles.findIndex((tile) => tile.id === id), 1, ...tilesOf(node)), place.shown);
  });
}

/**
 * Changes the fields of one tile.
 *
 * @param root the tree
 * @param id the tile id
 * @param patch the fields to set
 *
 * @return the new tree
 */
export function updateTile(root: LayoutNode, id: string, patch: Partial<Omit<Tile, "t" | "id">>): LayoutNode {
  const set = (tile: Tile): Tile => (tile.id === id ? { ...tile, ...patch } : tile);
  return mapPlaces(root, (place) => (place.t === "tile" ? set(place) : { ...place, tiles: place.tiles.map(set) }));
}

/** Shows a tile of a group. */
export function showTile(root: LayoutNode, id: string): LayoutNode {
  return mapPlaces(root, (place) => (place.t === "group" && holds(place, id) ? { ...place, shown: place.tiles.findIndex((tile) => tile.id === id) } : place));
}

/** Moves a tile of a group to position `index` of its strip; the group keeps showing the tile it showed. */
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

/** A side of a place or of the whole tree. */
export type Side = "left" | "right" | "top" | "bottom";

/** Where a moved tile goes on its target: beside it, or into its group. */
export type Zone = Side | "middle";

/**
 * The zone of a place under a pointer at `x`, `y`, each a fraction of the place: the middle half each way, else the
 * nearest side.
 */
export function zoneAt(x: number, y: number): Zone {
  if (Math.abs(x - 0.5) < 0.25 && Math.abs(y - 0.5) < 0.25) {
    return "middle";
  }
  return Math.abs(x - 0.5) > Math.abs(y - 0.5) ? (x < 0.5 ? "left" : "right") : y < 0.5 ? "top" : "bottom";
}

/** Puts a tile along one edge of the whole tree. */
function dockTile(root: LayoutNode, tile: Tile, side: Side): LayoutNode {
  const dir: Direction = side === "left" || side === "right" ? "row" : "col";
  const first = side === "left" || side === "top";
  if (root.t === "split" && root.dir === dir) {
    const share = root.sizes.reduce((sum, size) => sum + size, 0) / root.sizes.length;
    return { ...root, kids: first ? [tile, ...root.kids] : [...root.kids, tile], sizes: first ? [share, ...root.sizes] : [...root.sizes, share] };
  }
  return makeSplit(dir, first ? [tile, root] : [root, tile]);
}

/** The structure of a tree without its sizes and shown tiles: two trees that read the same look the same. */
function shapeOf(node: LayoutNode): string {
  if (node.t === "split") {
    return `${node.dir}(${node.kids.map(shapeOf).join(" ")})`;
  }
  return node.t === "tile" ? node.id : `[${node.tiles.map((tile) => tile.id).join(" ")}]`;
}

/**
 * Moves a tile: beside the place of `target` on one side, or into it as a group (`middle`); a null target stands for the
 * whole tree and takes a side only. A move that would leave the layout as it is returns `root` itself.
 *
 * @param root the tree
 * @param id the tile to move
 * @param target a tile of the place it goes to, or null
 * @param zone the side or the middle
 *
 * @return the new tree, or `root` when nothing changes
 */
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

/** A place's rectangle in the unit square, from the weights alone. */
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

/**
 * The place next to a tile's on one side: the one touching that edge with the longest common stretch.
 *
 * @param root the tree
 * @param id a tile
 * @param side the side
 *
 * @return the id of the shown tile of the neighbour, or null at the edge of the tree
 */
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

/**
 * Moves the divider after child `index` of a split by `delta` (a fraction of the split's whole size): the child before it
 * grows and the one after it shrinks, and neither goes below its minimum (a fraction). A move that cannot keep both above
 * them is cut back to the limit; a pair too small for both minimums stays unchanged.
 *
 * @param sizes the split's weights
 * @param index the child before the divider
 * @param delta the move as a fraction of the whole
 * @param min the smallest share of the child before the divider as a fraction of the whole
 * @param minAfter the smallest share of the child after it
 *
 * @return the new weights, with the same sum
 */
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

/**
 * The stored weights of `count` parts a view stacks, from the tile's `sizes` setting; equal when it holds none or
 * another number of parts.
 */
export function partSizes(setting: JsonValue | undefined, count: number): number[] {
  const fits = Array.isArray(setting) && setting.length === count && setting.every((size) => typeof size === "number" && size > 0);
  return fits ? (setting as number[]) : Array.from({ length: count }, () => 1);
}

/**
 * Sets the weights of the split at `path` (child indexes from the root).
 *
 * @param root the tree
 * @param path the indexes leading to the split
 * @param sizes the new weights
 *
 * @return the new tree
 */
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

/**
 * The smallest size a tree needs so that no tile is below `tile_min` (a group adds its tab strip): a row adds its children's widths and dividers, a
 * column takes the widest child, and the other way for the height.
 *
 * @param node the tree
 *
 * @return the width and height in CSS pixels
 */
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

/** One thing a device can show: a stream through a view. */
export interface Offer {
  stream: string;
  view: string;
}

/** A preset: its id, the label of its button and the tile count it needs. */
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

/**
 * Builds the tree of a preset for one device: the tiles take the device's offers in order and repeat them from the
 * start when the preset has more tiles than the device has offers. A device with no offer gets tiles with no stream.
 *
 * @param id the preset id
 * @param device the device address
 * @param offers what the device can show, the most useful first
 *
 * @return the tree; the single tile for an unknown id
 */
export function applyPreset(id: string, device: string, offered: Offer[]): LayoutNode {
  // L(f) shows nothing until its measurement is chosen: no preset puts it in a tile on its own.
  const offers = offered.filter((offer) => offer.view !== "phase_noise");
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

/**
 * Copies a tree giving every tile a fresh id, so a saved default can be used for many tabs.
 *
 * @param node the tree
 *
 * @return the copy
 */
export function freshIds(node: LayoutNode): LayoutNode {
  const fresh = (tile: Tile): Tile => ({ ...tile, id: newTileId(), settings: { ...tile.settings } });
  if (node.t === "split") {
    return { ...node, kids: node.kids.map(freshIds), sizes: [...node.sizes] };
  }
  return node.t === "tile" ? fresh(node) : { ...node, tiles: node.tiles.map(fresh) };
}

/**
 * Points every tile of a tree at another device, keeping each tile's view when the device's schema accepts it and
 * otherwise taking the offers in order.
 *
 * @param node the tree
 * @param device the device address
 * @param offers what the device can show
 *
 * @return the new tree
 */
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

/**
 * The tab name: its own name, or the names of its devices.
 *
 * @param layout the tab
 * @param nameOf the display name of a device id
 *
 * @return the text on the tab
 */
export function tabTitle(layout: Layout, nameOf: (device: string) => string): string {
  if (layout.name !== "") {
    return layout.name;
  }
  return [...new Set(tilesOf(layout.root).map((tile) => nameOf(tile.device)))].join(" + ");
}

/**
 * A workspace with no tab.
 *
 * @return the workspace
 */
export function emptyWorkspace(): Workspace {
  return { version: layout_version, tabs: [], active: 0, defaults: {} };
}

/**
 * Adds a tab at the end and makes it the active one.
 *
 * @param ws the workspace
 * @param root the tree of the new tab
 *
 * @return the new workspace
 */
export function addTab(ws: Workspace, root: LayoutNode): Workspace {
  return { ...ws, tabs: [...ws.tabs, { name: "", root }], active: ws.tabs.length };
}

/**
 * Moves a tile of the active tab to another tab, as a new column on its right, and makes that tab the active one. The
 * only tile of a tab stays.
 *
 * @param ws the workspace
 * @param id the tile
 * @param to the index of the tab it goes to
 *
 * @return the new workspace, or `ws` itself when nothing changes
 */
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

/** The tree without the tiles that do not show `device`, or null when none does. */
function onlyOf(root: LayoutNode, device: string): LayoutNode | null {
  const all = tilesOf(root);
  return all.some((tile) => tile.device === device) ? all.filter((tile) => tile.device !== device).reduce((tree, tile) => closeTile(tree, tile.id), root) : null;
}

/** The tree with the device's tiles replaced by those of `saved`, or of `start`; other devices' tiles stay as they are. */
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

/**
 * Follows a change of what a device offers (a mode switch): the tab keeps its tree for the old offer, and the device's
 * tiles become those of the new one — as arranged the last time, else the start layout.
 *
 * @param layout the tab
 * @param device the device address
 * @param offers what the device offers now
 * @param start builds the start layout of the device as it is now
 *
 * @return the tab, with the same `root` when no tile had to move; null when the offer is the one already recorded
 */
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

/**
 * The first tab that shows a device.
 *
 * @param ws the workspace
 * @param device the device address
 *
 * @return the tab index, -1 when no tab shows it
 */
export function tabShowing(ws: Workspace, device: string): number {
  return ws.tabs.findIndex((tab) => tilesOf(tab.root).some((tile) => tile.device === device));
}

/**
 * The JSON text of a workspace, as stored and as exported.
 *
 * @param ws the workspace
 *
 * @return the text
 */
export function serialiseWorkspace(ws: Workspace): string {
  return JSON.stringify({ ...ws, version: layout_version });
}

/** Whether a value is a plain object. */
function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

/**
 * Reads a node of the stored form; anything that does not have the shape is refused.
 *
 * @param raw the parsed JSON
 *
 * @return the node with fresh tile ids, or null
 */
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

/**
 * The steps that bring an older stored form to the next version. Version 1 named a tile's device by a session id, and
 * a stored id cannot be trusted to name the same device in a later run: its tabs are dropped; the saved defaults are
 * retargeted when used and stay. Every tree of version 2 is one of version 3.
 */
const migrations: Record<number, (raw: Record<string, unknown>) => Record<string, unknown>> = {
  1: (raw) => ({ ...raw, tabs: [], active: 0 }),
  2: (raw) => raw, // version 3 adds groups
};

/**
 * Reads the JSON text of a workspace. A text that is not JSON, has no version or comes from a newer version is
 * refused; older versions pass through their migrations; a tab or default whose tree is invalid is dropped.
 *
 * @param text the stored or imported text
 *
 * @return the workspace, or null when the text holds none
 */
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
