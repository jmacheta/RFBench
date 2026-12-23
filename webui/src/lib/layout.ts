/**
 * The layout model: a split tree of tiles (a tile shows one view of one stream of one device), tabs of layouts, the
 * presets, the pure tree operations and the versioned JSON form kept in localStorage and in the export file. No Svelte;
 * every operation returns a new tree and leaves its input alone.
 */

import type { JsonValue } from "./panel";

/** The version of the JSON form; `parseWorkspace` refuses a newer one. */
export const layout_version = 2;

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

/** A split: the children and their relative sizes (weights; only the ratios count). */
export interface Split {
  t: "split";
  dir: Direction;
  kids: LayoutNode[];
  sizes: number[];
}

/** A node of the tree. */
export type LayoutNode = Tile | Split;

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

/**
 * The tiles of a tree in reading order.
 *
 * @param node the tree
 *
 * @return its tiles
 */
export function tilesOf(node: LayoutNode): Tile[] {
  return node.t === "tile" ? [node] : node.kids.flatMap(tilesOf);
}

/**
 * Replaces the node that satisfies `match` through `change`; the rest of the tree is shared.
 *
 * @param node the tree
 * @param match the test for the node to replace
 * @param change the replacement of the matched node
 *
 * @return the new tree
 */
function mapNode(node: LayoutNode, match: (candidate: LayoutNode) => boolean, change: (found: LayoutNode) => LayoutNode): LayoutNode {
  if (match(node)) {
    return change(node);
  }
  if (node.t === "tile") {
    return node;
  }
  return { ...node, kids: node.kids.map((kid) => mapNode(kid, match, change)) };
}

/**
 * Splits a tile: `fresh` goes after it in the given direction. A parent that already lays out in that direction takes
 * the new tile as one more child and the tile's share is halved; otherwise the tile becomes a split of the two.
 *
 * @param root the tree
 * @param id the id of the tile to split
 * @param dir the direction of the split
 * @param fresh the new tile
 *
 * @return the new tree
 */
export function splitTile(root: LayoutNode, id: string, dir: Direction, fresh: Tile): LayoutNode {
  const hit = (node: LayoutNode): boolean => node.t === "split" && node.dir === dir && node.kids.some((kid) => kid.t === "tile" && kid.id === id);
  const inParent = (parent: LayoutNode): LayoutNode => {
    const split = parent as Split;
    const at = split.kids.findIndex((kid) => kid.t === "tile" && kid.id === id);
    const half = split.sizes[at] / 2;
    const kids = [...split.kids];
    const sizes = [...split.sizes];
    kids.splice(at + 1, 0, fresh);
    sizes.splice(at, 1, half, half);
    return { ...split, kids, sizes };
  };
  const anywhere = (node: LayoutNode): LayoutNode => {
    if (node.t === "tile") {
      return node.id === id ? makeSplit(dir, [node, fresh]) : node;
    }
    return hit(node) ? inParent(node) : { ...node, kids: node.kids.map(anywhere) };
  };
  return anywhere(root);
}

/**
 * Closes a tile. A split left with one child is replaced by that child; the last tile of a tree cannot be closed.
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
  const kept = root.kids.flatMap((kid, index) => (kid.t === "tile" && kid.id === id ? [] : [{ kid, size: root.sizes[index] }]));
  const kids = kept.map((entry) => (entry.kid.t === "tile" ? entry.kid : closeTile(entry.kid, id)));
  if (kids.length === 1) {
    return kids[0];
  }
  return { ...root, kids, sizes: kept.map((entry) => entry.size) };
}

/**
 * Replaces a tile with a subtree.
 *
 * @param root the tree
 * @param id the id of the tile to replace
 * @param node the subtree that takes its place
 *
 * @return the new tree
 */
export function replaceTile(root: LayoutNode, id: string, node: LayoutNode): LayoutNode {
  return mapNode(root, (candidate) => candidate.t === "tile" && candidate.id === id, () => node);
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
  return mapNode(root, (node) => node.t === "tile" && node.id === id, (node) => ({ ...(node as Tile), ...patch }));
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
  if (root.t === "tile") {
    return root;
  }
  const [first, ...rest] = path;
  return { ...root, kids: root.kids.map((kid, index) => (index === first ? setSizes(kid, rest, sizes) : kid)) };
}

/**
 * The smallest size a tree needs so that no tile is below `tile_min`: a row adds its children's widths and dividers, a
 * column takes the widest child, and the other way for the height.
 *
 * @param node the tree
 *
 * @return the width and height in CSS pixels
 */
export function minSize(node: LayoutNode): { width: number; height: number } {
  if (node.t === "tile") {
    return { ...tile_min };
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
export function applyPreset(id: string, device: string, offers: Offer[]): LayoutNode {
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
  return node.t === "tile" ? { ...node, id: newTileId(), settings: { ...node.settings } } : { ...node, kids: node.kids.map(freshIds), sizes: [...node.sizes] };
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
 * retargeted when used and stay.
 */
const migrations: Record<number, (raw: Record<string, unknown>) => Record<string, unknown>> = {
  1: (raw) => ({ ...raw, tabs: [], active: 0 }),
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
