import { describe, expect, it } from "vitest";
import {
  closeTab,
  dropBlankTabs,
  followMode,
  withRoot,
  partSizes,
  replaceTile,
  addTab,
  applyPreset,
  closeTile,
  divider_size,
  emptyWorkspace,
  layout_version,
  makeSplit,
  makeTile,
  minSize,
  parseWorkspace,
  presets,
  resizeSizes,
  retarget,
  serialiseWorkspace,
  setSizes,
  splitTile,
  tabShowing,
  tabTitle,
  tile_min,
  tilesOf,
  updateTile,
  freshIds,
  moveTile,
  moveToTab,
  neighbourOf,
  placesOf,
  reorderTile,
  showTile,
  shownOf,
  strip_height,
  zoneAt,
  type Group,
  type Layout,
  type Offer,
  type Workspace,
  type LayoutNode,
  type Split,
  type Tile,
} from "./layout";

const offers = [
  { stream: "s", view: "trace" },
  { stream: "s", view: "waterfall" },
];

/** In reading order. */
const views = (node: LayoutNode): string[] => tilesOf(node).map((tile) => tile.view);

describe("splitTile", () => {
  it("turns a single tile into a split of the tile and the new one", () => {
    const first = makeTile("d", "s", "trace");
    const fresh = makeTile("d", "s", "waterfall");
    const root = splitTile(first, first.id, "row", fresh) as Split;
    expect(root.dir).toBe("row");
    expect(root.kids).toEqual([first, fresh]);
    expect(root.sizes).toEqual([1, 1]);
  });
  it("adds a child to a parent of the same direction and halves the tile's share", () => {
    const a = makeTile("d", "s", "trace");
    const b = makeTile("d", "s", "waterfall");
    const fresh = makeTile("d", "s", "trace");
    const root = splitTile(makeSplit("row", [a, b], [3, 1]), a.id, "row", fresh) as Split;
    expect(root.kids.map((kid) => (kid as Tile).id)).toEqual([a.id, fresh.id, b.id]);
    expect(root.sizes).toEqual([1.5, 1.5, 1]);
  });
  it("nests a split of the other direction inside the cell", () => {
    const a = makeTile("d", "s", "trace");
    const b = makeTile("d", "s", "waterfall");
    const fresh = makeTile("d", "s", "trace");
    const root = splitTile(makeSplit("row", [a, b]), a.id, "col", fresh) as Split;
    expect(root.kids).toHaveLength(2);
    expect((root.kids[0] as Split).dir).toBe("col");
    expect(tilesOf(root)).toHaveLength(3);
  });
  it("leaves the input untouched", () => {
    const a = makeTile("d", "s", "trace");
    const root = makeSplit("row", [a, makeTile("d", "s", "waterfall")]);
    const copy = structuredClone(root);
    splitTile(root, a.id, "row", makeTile("d", "s", "trace"));
    expect(root).toEqual(copy);
  });
});

describe("closeTile", () => {
  it("collapses a split left with one child", () => {
    const a = makeTile("d", "s", "trace");
    const b = makeTile("d", "s", "waterfall");
    expect(closeTile(makeSplit("row", [a, b]), a.id)).toEqual(b);
  });
  it("keeps the other children's sizes", () => {
    const a = makeTile("d", "s", "trace");
    const b = makeTile("d", "s", "waterfall");
    const c = makeTile("d", "s", "trace");
    const root = closeTile(makeSplit("row", [a, b, c], [1, 2, 3]), b.id) as Split;
    expect(root.sizes).toEqual([1, 3]);
  });
  it("collapses a nested split", () => {
    const a = makeTile("d", "s", "trace");
    const b = makeTile("d", "s", "waterfall");
    const c = makeTile("d", "s", "trace");
    const root = closeTile(makeSplit("row", [a, makeSplit("col", [b, c])]), b.id) as Split;
    expect(root.kids).toEqual([a, c]);
  });
  it("does not close the last tile", () => {
    const a = makeTile("d", "s", "trace");
    expect(closeTile(a, a.id)).toBe(a);
  });
});

describe("resizeSizes", () => {
  it("moves the divider by a fraction of the whole", () => {
    expect(resizeSizes([1, 1], 0, 0.25, 0.1)).toEqual([1.5, 0.5]);
  });
  it("clamps both neighbours at the minimum", () => {
    expect(resizeSizes([1, 1], 0, 5, 0.1)[1]).toBeCloseTo(0.2);
    expect(resizeSizes([1, 1], 0, -5, 0.1)[0]).toBeCloseTo(0.2);
  });
  it("clamps each side at its own minimum, as beside a nested split", () => {
    expect(resizeSizes([1, 1], 0, 5, 0.1, 0.4)[1]).toBeCloseTo(0.8);
    expect(resizeSizes([1, 1], 0, -5, 0.3, 0.1)[0]).toBeCloseTo(0.6);
  });
  it("keeps the sum and the other children", () => {
    const next = resizeSizes([1, 2, 1], 1, 0.1, 0.05);
    expect(next[0]).toBe(1);
    expect(next[2] + next[1]).toBeCloseTo(3);
    expect(next[1]).toBeCloseTo(2.4);
  });
  it("leaves a pair too small for two minimums as it is", () => {
    const sizes = [0.1, 0.1, 9.8];
    expect(resizeSizes(sizes, 0, 0.3, 0.2)).toBe(sizes);
  });
});

describe("setSizes and updateTile", () => {
  it("sets the sizes of a nested split by path", () => {
    const root = makeSplit("row", [makeTile("d", "s", "trace"), makeSplit("col", [makeTile("d", "s", "trace"), makeTile("d", "s", "waterfall")])]);
    const next = setSizes(root, [1], [3, 1]) as Split;
    expect((next.kids[1] as Split).sizes).toEqual([3, 1]);
    expect(next.sizes).toEqual([1, 1]);
  });
  it("changes one tile's fields", () => {
    const a = makeTile("d", "s", "trace");
    const root = makeSplit("row", [a, makeTile("d", "s", "waterfall")]);
    const next = updateTile(root, a.id, { view: "waterfall", settings: { rows: 50 } });
    expect(tilesOf(next)[0]).toMatchObject({ view: "waterfall", settings: { rows: 50 }, id: a.id });
  });
});

describe("minSize", () => {
  it("adds along the split direction and takes the widest across it", () => {
    const row = makeSplit("row", [makeTile("d", "s", "trace"), makeTile("d", "s", "trace")]);
    expect(minSize(row)).toEqual({ width: 2 * tile_min.width + divider_size, height: tile_min.height });
    const grid = applyPreset("2x2", "d", offers);
    expect(minSize(grid)).toEqual({ width: 2 * tile_min.width + divider_size, height: 2 * tile_min.height + divider_size });
  });
});

describe("applyPreset", () => {
  it("builds every preset with its tile count", () => {
    for (const preset of presets) {
      expect(tilesOf(applyPreset(preset.id, "d", offers))).toHaveLength(preset.tiles);
    }
  });
  it("fills the tiles with the offers in order and repeats them", () => {
    expect(views(applyPreset("2x2", "d", offers))).toEqual(["trace", "waterfall", "trace", "waterfall"]);
    expect(views(applyPreset("2v", "d", offers))).toEqual(["trace", "waterfall"]);
    // L(f) and the trend are chosen by hand: no preset fills a tile with them
    expect(views(applyPreset("2x2", "d", [...offers, { stream: "a", view: "phase_noise" }, { stream: "a", view: "trend" }]))).toEqual(["trace", "waterfall", "trace", "waterfall"]);
  });
  it("lays out the shapes", () => {
    expect((applyPreset("2h", "d", offers) as Split).dir).toBe("row");
    expect((applyPreset("2v", "d", offers) as Split).dir).toBe("col");
    const onePlusTwo = applyPreset("1+2", "d", offers) as Split;
    expect(onePlusTwo.dir).toBe("row");
    expect((onePlusTwo.kids[1] as Split).dir).toBe("col");
  });
  it("gives tiles with no stream to a device with no offer", () => {
    expect(tilesOf(applyPreset("2h", "d", []))).toEqual([expect.objectContaining({ stream: "", view: "" }), expect.objectContaining({ stream: "", view: "" })]);
  });
  it("gives fresh ids to every tile", () => {
    const ids = tilesOf(applyPreset("2x2", "d", offers)).map((tile) => tile.id);
    expect(new Set(ids).size).toBe(4);
  });
});

describe("retarget", () => {
  it("points the tiles at another device, keeping the views it offers and filling the rest in order", () => {
    const tree = applyPreset("2h", "a", [
      { stream: "old", view: "trace" },
      { stream: "old", view: "waterfall" },
    ]);
    const next = tilesOf(retarget(tree, "b", [{ stream: "new", view: "trace" }, { stream: "new", view: "waterfall" }]));
    expect(next.map((tile) => [tile.device, tile.stream, tile.view])).toEqual([
      ["b", "new", "trace"],
      ["b", "new", "waterfall"],
    ]);
  });
});

describe("a layout made from a tab of two devices", () => {
  const spectrum = [{ stream: "s", view: "trace" }, { stream: "s", view: "waterfall" }];
  const tab = makeSplit("row", [makeTile("a", "s", "waterfall"), makeSplit("col", [makeTile("b", "s", "waterfall"), makeTile("b", "x", "vna_smith")])]);
  const shown = (node: LayoutNode) => tilesOf(node).map((tile) => [tile.device, tile.stream, tile.view]);

  it("retargets every tile to the one device, both waterfalls kept and the view it lacks filled from the offers", () => {
    expect(shown(retarget(tab, "c", spectrum))).toEqual([
      ["c", "s", "waterfall"],
      ["c", "s", "waterfall"],
      ["c", "s", "trace"],
    ]);
  });
  it("gives a preset the tiles of the chosen device only", () => {
    expect(shown(applyPreset("2h", "b", spectrum))).toEqual([
      ["b", "s", "trace"],
      ["b", "s", "waterfall"],
    ]);
  });
});

describe("followMode", () => {
  const vna = [{ stream: "s_parameters", view: "vna_logmag" }, { stream: "s_parameters", view: "vna_smith" }];
  const spectrum = [{ stream: "spectrum", view: "trace" }];
  const one = () => makeTile("a", "spectrum", "trace");

  it("shows one spectrum plot for four VNA plots, leaves another device and brings each mode's layout back", () => {
    const other = makeTile("b", "rx", "trace");
    const four = applyPreset("2x2", "a", vna);
    const start = { root: replaceTile(four, tilesOf(four)[3].id, other) };
    const first = followMode(start, "a", vna, one)!;
    expect(first.root).toBe(start.root);
    expect(followMode(first, "a", vna, one)).toBeNull();
    const sa = followMode(first, "a", spectrum, one)!;
    expect(tilesOf(sa.root).map((tile) => [tile.device, tile.stream])).toEqual([["a", "spectrum"], ["b", "rx"]]);
    // A reload gives every tile a new id.
    const reloaded = parseWorkspace(serialiseWorkspace({ version: layout_version, tabs: [sa], active: 0, defaults: {} }))!.tabs[0];
    const back = followMode(reloaded, "a", vna, one)!;
    expect(tilesOf(back.root).map((tile) => [tile.device, tile.view])).toEqual(tilesOf(start.root).map((tile) => [tile.device, tile.view]));
    expect(tilesOf(back.root)[3].id).toBe(tilesOf(reloaded.root)[1].id);
  });

  it("keeps both tiles of another device that changed places in between", () => {
    const [mine, first, second] = [makeTile("a", "s_parameters", "vna_logmag"), makeTile("b", "rx", "trace"), makeTile("b", "rx", "waterfall")];
    const start = { root: makeSplit("row", [mine, first, second]) };
    const narrow = followMode(followMode(start, "a", vna, one)!, "a", spectrum, one)!;
    const root = narrow.root as Extract<typeof narrow.root, { t: "split" }>;
    const swapped = { ...narrow, root: { ...root, kids: [root.kids[0], root.kids[2], root.kids[1]] } };
    const back = followMode(swapped, "a", vna, one)!;
    expect(tilesOf(back.root).map((tile) => tile.id)).toEqual([mine.id, second.id, first.id]);
  });

  it("replaces a stored tree of another mode that has no record, and records a fitting one", () => {
    const stored = { root: applyPreset("2x2", "a", vna) };
    expect(tilesOf(followMode(stored, "a", spectrum, one)!.root)).toHaveLength(1);
    expect(followMode(stored, "c", spectrum, one)).toBeNull();
  });
});

describe("tabs", () => {
  it("names a tab by its devices", () => {
    const names = (device: string): string => `name of ${device}`;
    const root = makeSplit("row", [makeTile("a", "s", "trace"), makeTile("b", "s", "trace"), makeTile("a", "s", "waterfall")]);
    expect(tabTitle(root, names)).toBe("name of a + name of b");
  });
  it("adds a tab and finds the tab that shows a device", () => {
    let ws = addTab(emptyWorkspace(), makeTile("a", "s", "trace"));
    ws = addTab(ws, makeTile("b", "s", "trace"));
    expect(ws.active).toBe(1);
    expect(tabShowing(ws, "a")).toBe(0);
    expect(tabShowing(ws, "b")).toBe(1);
    expect(tabShowing(ws, "c")).toBe(-1);
  });
});

describe("serialisation", () => {
  const sample = () => {
    let ws = addTab(emptyWorkspace(), applyPreset("1+2", "a", offers));
    ws = addTab(ws, makeTile("b", "s", "waterfall", { rows: 100, palette: "gray" }));
    ws.defaults["trace:spectrum"] = applyPreset("2h", "a", offers);
    return ws;
  };
  /** Without the ids, which a read gives anew. */
  const bare = (node: LayoutNode): unknown => JSON.parse(JSON.stringify(node, (key, value) => (key === "id" ? undefined : value)));

  it("writes the version and reads the same workspace back", () => {
    const ws = sample();
    const text = serialiseWorkspace(ws);
    expect(JSON.parse(text).version).toBe(layout_version);
    const back = parseWorkspace(text);
    expect(back).not.toBeNull();
    expect(back!.active).toBe(1);
    expect(back!.tabs.map((tab) => bare(tab.root))).toEqual(ws.tabs.map((tab) => bare(tab.root)));
    expect(bare(back!.defaults["trace:spectrum"])).toEqual(bare(ws.defaults["trace:spectrum"]));
  });
  it("refuses text that is not a workspace, has no version or another one", () => {
    expect(parseWorkspace("not json")).toBeNull();
    expect(parseWorkspace("[]")).toBeNull();
    expect(parseWorkspace(JSON.stringify({ tabs: [] }))).toBeNull();
    expect(parseWorkspace(JSON.stringify({ version: layout_version + 1, tabs: [] }))).toBeNull();
    expect(parseWorkspace(JSON.stringify({ version: layout_version - 1, tabs: [] }))).toBeNull();
  });
  it("refuses a version that is no whole number instead of throwing, and repairs a size that is no finite number", () => {
    expect(parseWorkspace(JSON.stringify({ version: 1.5, tabs: [] }))).toBeNull();
    const good = JSON.stringify({ t: "tile", device: "a", stream: "s", view: "trace" });
    const ws = parseWorkspace(`{"version":${layout_version},"tabs":[{"root":{"t":"split","dir":"row","kids":[${good},${good}],"sizes":[1e999,1]}}]}`)!;
    expect((ws.tabs[0].root as Split).sizes).toEqual([1, 1]);
  });
  it("drops a tab or default whose tree is invalid and keeps the rest", () => {
    const good = { t: "tile", device: "a", stream: "s", view: "trace", settings: {} };
    const text = JSON.stringify({
      version: layout_version,
      active: 7,
      tabs: [{ name: "x", root: { t: "tile", device: 3 } }, { name: "y", root: good }, { root: { t: "split", dir: "diagonal", kids: [good] } }],
      defaults: { k: { t: "nope" }, j: good },
    });
    const ws = parseWorkspace(text)!;
    expect(ws.tabs.map((tab) => tilesOf(tab.root)[0].device)).toEqual(["a"]);
    expect(ws.active).toBe(0);
    expect(Object.keys(ws.defaults)).toEqual(["j"]);
  });
  it("repairs sizes that do not match the children", () => {
    const good = { t: "tile", device: "a", stream: "s", view: "trace" };
    const ws = parseWorkspace(JSON.stringify({ version: layout_version, tabs: [{ root: { t: "split", dir: "row", kids: [good, good], sizes: [1] } }] }))!;
    expect((ws.tabs[0].root as Split).sizes).toEqual([1, 1]);
  });
});

describe("groups and moves", () => {
  const tile = (id: string): Tile => ({ t: "tile", id, device: "d", stream: "s", view: "trace", settings: {} });
  const [a, b, c] = [tile("a"), tile("b"), tile("c")];
  const row = makeSplit("row", [a, b, c], [1, 2, 3]);
  const group = (shown: number, ...tiles: Tile[]): Group => ({ t: "group", tiles, shown });

  it("splits a place on the side a tile is dropped on", () => {
    expect(moveTile(row, "c", "a", "top")).toEqual(makeSplit("row", [makeSplit("col", [c, a]), b], [1, 2]));
    expect(moveTile(makeSplit("row", [a, b]), "b", "a", "left")).toEqual(makeSplit("row", [b, a]));
    expect(moveTile(makeSplit("row", [a, b]), "a", null, "bottom")).toEqual(makeSplit("col", [b, a]));
  });

  it("joins a group by the middle and shows the newcomer", () => {
    const joined = moveTile(row, "c", "a", "middle");
    expect(joined).toEqual(makeSplit("row", [group(1, a, c), b], [1, 2]));
    expect(placesOf(joined).map(shownOf)).toEqual([c, b]);
    expect(tilesOf(joined)).toEqual([a, c, b]);
    expect(moveTile(joined, "b", "c", "middle")).toEqual(group(2, a, c, b));
  });

  it("leaves a group for a side, and a group of one is a tile again", () => {
    const grouped = makeSplit("row", [group(1, a, b), c]);
    expect(moveTile(grouped, "b", "a", "right")).toEqual(makeSplit("row", [a, b, c], [0.5, 0.5, 1]));
    expect(moveTile(grouped, "b", "b", "right")).toEqual(makeSplit("row", [a, b, c], [0.5, 0.5, 1]));
    expect(closeTile(group(1, a, b), "b")).toEqual(a);
    expect(closeTile(group(2, a, b, c), "a")).toEqual(group(1, b, c));
    expect(splitTile(group(0, a, b), "b", "row", c)).toEqual(makeSplit("row", [group(0, a, b), c]));
  });

  it("changes nothing for a drop on itself or where the tile already is", () => {
    const grouped = makeSplit("row", [group(0, a, b), c]);
    for (const [root, id, target, zone] of [
      [row, "a", "a", "middle"],
      [row, "a", "a", "left"],
      [row, "b", "a", "right"],
      [row, "a", "b", "left"],
      [row, "c", null, "right"],
      [grouped, "a", "b", "middle"],
      [a, "a", null, "right"],
    ] as const) {
      expect(moveTile(root, id, target, zone)).toBe(root);
    }
  });

  it("shows and reorders the tiles of a group", () => {
    expect(showTile(group(0, a, b), "b")).toEqual(group(1, a, b));
    expect(reorderTile(group(0, a, b, c), "a", 2)).toEqual(group(2, b, c, a));
    const same = group(0, a, b);
    expect(reorderTile(same, "a", -1)).toEqual(same);
    expect(updateTile(same, "b", { view: "waterfall" })).toEqual(group(0, a, { ...b, view: "waterfall" }));
  });

  it("finds the neighbour on each side from the weights", () => {
    const tree = makeSplit("row", [a, makeSplit("col", [b, c], [1, 3])]);
    expect(neighbourOf(tree, "a", "right")).toBe("c");
    expect(neighbourOf(tree, "b", "left")).toBe("a");
    expect(neighbourOf(tree, "b", "bottom")).toBe("c");
    expect(neighbourOf(tree, "a", "left")).toBeNull();
    expect(neighbourOf(tree, "b", "top")).toBeNull();
  });

  it("takes the zone from the pointer's place in the tile", () => {
    expect([zoneAt(0.5, 0.5), zoneAt(0.1, 0.5), zoneAt(0.9, 0.6), zoneAt(0.5, 0.1), zoneAt(0.4, 0.9)]).toEqual(["middle", "left", "right", "top", "bottom"]);
  });

  it("moves a tile to another tab, never the only one", () => {
    const ws = addTab(addTab(emptyWorkspace(), tile("x")), makeSplit("row", [a, b]));
    const next = moveToTab(ws, "a", 0);
    expect(next.tabs.map((tab) => tab.root)).toEqual([makeSplit("row", [tile("x"), a]), b]);
    expect(next.active).toBe(0);
    expect(moveToTab(next, "x", 1).tabs[0].root).toEqual(a);
    expect(moveToTab(ws, "a", 1)).toBe(ws);
    const single = { ...ws, active: 0 };
    expect(moveToTab(single, "x", 1)).toBe(single);
  });

  it("keeps groups through the stored form, and reads no other version", () => {
    const ws = addTab(emptyWorkspace(), makeSplit("row", [group(1, a, b), c]));
    const read = parseWorkspace(serialiseWorkspace(ws)) as Workspace;
    const root = read.tabs[0].root as Split;
    expect(root.kids[0]).toMatchObject({ t: "group", shown: 1, tiles: [{ view: "trace" }, { view: "trace" }] });
    expect(new Set(tilesOf(root).map((entry) => entry.id)).size).toBe(3);
    const stored = (root_: unknown, version = layout_version): Workspace | null => parseWorkspace(JSON.stringify({ version, tabs: [{ root: root_ }], active: 0 }));
    expect(stored({ t: "group", shown: 7, tiles: [a] })?.tabs[0].root).toMatchObject({ t: "tile" });
    expect(stored({ t: "group", tiles: [a, row] })?.tabs).toEqual([]);
    expect(stored(row, 2)).toBeNull();
  });

  it("follows a mode change and copies a tree with groups", () => {
    const offers: Offer[] = [{ stream: "v", view: "vna_logmag" }];
    const layout: Layout = { root: makeSplit("row", [group(0, a, b), c]), shown: { d: "s|trace" } };
    const next = followMode(layout, "d", offers, () => makeTile("d", "v", "vna_logmag")) as Layout;
    expect(tilesOf(next.root).map((entry) => entry.view)).toEqual(["vna_logmag"]);
    const back = followMode(next, "d", [{ stream: "s", view: "trace" }], () => a) as Layout;
    expect(back.root).toEqual(layout.root);
    expect(tilesOf(freshIds(layout.root))).toHaveLength(3);
    expect(tilesOf(retarget(layout.root, "e", offers)).every((entry) => entry.device === "e")).toBe(true);
  });

  it("gives a group room for its strip", () => {
    expect(minSize(group(0, a, b))).toEqual({ width: tile_min.width, height: tile_min.height + strip_height });
  });
});

describe("the edges of moving, dividing and reading back", () => {
  const tile = (view: string) => makeTile("d", "s", view);
  const row = (...kids: LayoutNode[]) => makeSplit("row", kids, kids.map((_, index) => index + 1));

  it("halves the split's share for a tile put before or after", () => {
    const [a, b, c] = [tile("a"), tile("b"), tile("c")];
    const after = splitTile(row(a, b), b.id, "row", c);
    expect(views(after)).toEqual(["a", "b", "c"]);
    expect(after).toMatchObject({ sizes: [1, 1, 1] });
    expect(views(splitTile(row(a, b), b.id, "row", c, true))).toEqual(["a", "c", "b"]);
    expect(splitTile(row(a, b), "none", "row", c)).toEqual(row(a, b));
  });

  it("tells the zone by the nearest side outside the middle half", () => {
    expect(zoneAt(0.5, 0.5)).toBe("middle");
    expect(zoneAt(0.26, 0.74)).toBe("middle");
    expect(zoneAt(0.25, 0.5)).toBe("left");
    expect(zoneAt(0.75, 0.5)).toBe("right");
    expect(zoneAt(0.5, 0.25)).toBe("top");
    expect(zoneAt(0.5, 0.75)).toBe("bottom");
  });

  it("docks along the whole tree with the average weight, or wraps the other direction", () => {
    const [a, b, c] = [tile("a"), tile("b"), tile("c")];
    const tree = row(a, b, c);
    expect(moveTile(tree, a.id, null, "right")).toMatchObject({ dir: "row", sizes: [2, 3, 2.5] });
    expect(views(moveTile(tree, c.id, null, "left"))).toEqual(["c", "a", "b"]);
    const down = moveTile(tree, a.id, null, "bottom");
    expect(down).toMatchObject({ t: "split", dir: "col" });
    expect(views(down)).toEqual(["b", "c", "a"]);
    expect(views(moveTile(tree, c.id, null, "top"))).toEqual(["c", "a", "b"]);
    expect(moveTile(tree, "none", null, "top")).toBe(tree);
    expect(moveTile(a, a.id, null, "top")).toBe(a);
  });

  it("finds the neighbour with the longest common edge, and none past the edge of the tree", () => {
    const [a, b, c, d] = [tile("a"), tile("b"), tile("c"), tile("d")];
    const tree = makeSplit("row", [a, makeSplit("col", [b, c, d], [1, 3, 1])], [1, 1]);
    expect(neighbourOf(tree, a.id, "right")).toBe(c.id);
    expect(neighbourOf(tree, c.id, "left")).toBe(a.id);
    expect(neighbourOf(tree, c.id, "top")).toBe(b.id);
    expect(neighbourOf(tree, c.id, "bottom")).toBe(d.id);
    expect(neighbourOf(tree, c.id, "right")).toBeNull();
    expect(neighbourOf(tree, b.id, "top")).toBeNull();
    expect(neighbourOf(tree, "none", "top")).toBeNull();
  });

  it("keeps equal weights for another number of parts, or for weights that are none", () => {
    expect(partSizes([2, 3], 2)).toEqual([2, 3]);
    for (const stored of [undefined, "x", [1], [1, 2, 3], [1, 0], [1, "2"]]) {
      expect(partSizes(stored as never, 2), JSON.stringify(stored)).toEqual([1, 1]);
    }
  });

  it("sets the sizes of a split deep in the tree and leaves a tile alone", () => {
    const tree = row(tile("a"), makeSplit("col", [tile("b"), tile("c")]));
    expect((setSizes(tree, [1], [3, 4]) as { kids: { sizes: number[] }[] }).kids[1].sizes).toEqual([3, 4]);
    const lone = tile("a");
    expect(setSizes(lone, [0], [1])).toBe(lone);
    expect(setSizes(lone, [], [1])).toBe(lone);
  });

  it("copies a preset's sizes and settings, not the same objects", () => {
    const tree = applyPreset("2v", "d", offers);
    const copy = freshIds(tree) as { sizes: number[]; kids: { id: string; settings: object }[] };
    expect(copy.sizes).toEqual([1.5, 1]);
    expect(copy.sizes).not.toBe((tree as { sizes: number[] }).sizes);
    expect(copy.kids[0].id).not.toBe(tilesOf(tree)[0].id);
    expect(copy.kids[0].settings).not.toBe(tilesOf(tree)[0].settings);
  });

  it("gives a tile of a device with no offer no stream, and every new tile its own id", () => {
    const tiles = tilesOf(applyPreset("2x2", "d", []));
    expect(tiles.map((entry) => [entry.stream, entry.view])).toEqual(Array(4).fill(["", ""]));
    expect(new Set(tiles.map((entry) => entry.id)).size).toBe(4);
    expect(tilesOf(retarget(tiles[0], "e", []))[0]).toMatchObject({ device: "e", stream: "", view: "" });
  });

  it("moves no tile to the tab it is on, to none, or away from a tab of one", () => {
    let ws = addTab(addTab(emptyWorkspace(), row(tile("a"), tile("b"))), tile("c"));
    ws = { ...ws, active: 0 };
    const id = tilesOf(ws.tabs[0].root)[0].id;
    expect(moveToTab(ws, id, 0)).toBe(ws);
    expect(moveToTab(ws, id, 5)).toBe(ws);
    expect(moveToTab(ws, "none", 1)).toBe(ws);
    expect(moveToTab(emptyWorkspace(), id, 1).tabs).toEqual([]);
    expect(moveToTab({ ...ws, active: 1 }, tilesOf(ws.tabs[1].root)[0].id, 0).active).toBe(1);
    expect(tabShowing(ws, "d")).toBe(0);
    expect(tabShowing(ws, "e")).toBe(-1);
  });

  it("reads only what has the shape, and drops what has not", () => {
    const read = (body: unknown) => parseWorkspace(JSON.stringify(body));
    expect(parseWorkspace("{")).toBeNull();
    for (const body of [null, [], { tabs: [] }, { version: 1.5 }, { version: layout_version - 1 }, { version: layout_version + 1 }, { version: "3" }]) {
      expect(read(body), JSON.stringify(body)).toBeNull();
    }
    const good = { t: "tile", device: "d", stream: "s", view: "v" };
    const roots = (trees: unknown[], extra: object = {}) => read({ version: layout_version, tabs: trees.map((root) => ({ root })), ...extra })!;
    const bad = [null, 3, { t: "tile", device: 1, stream: "s", view: "v" }, { t: "tile", device: "d", view: "v" }, { t: "tile", device: "d", stream: "s" },
      { t: "group", tiles: [] }, { t: "group", tiles: [{ t: "split", dir: "row", kids: [good] }] }, { t: "split", dir: "up", kids: [good] },
      { t: "split", dir: "row", kids: [] }, { t: "split", dir: "row", kids: [good, null] }, { t: "other" }];
    expect(roots(bad).tabs).toEqual([]);
    for (const sizes of [undefined, [1], [1, 0], [1, "2"]]) {
      expect((roots([{ t: "split", dir: "col", kids: [good, good], sizes }]).tabs[0].root as { sizes: number[] }).sizes).toEqual([1, 1]);
    }
    expect((roots([{ t: "split", dir: "row", kids: [good, good], sizes: [3, 4] }]).tabs[0].root as { sizes: number[] }).sizes).toEqual([3, 4]);
    expect(roots([{ t: "group", tiles: [good, good], shown: 1 }]).tabs[0].root).toMatchObject({ t: "group", shown: 1 });
    expect(roots([{ t: "group", tiles: [good, good], shown: "1" }]).tabs[0].root).toMatchObject({ shown: 0 });
    expect(read({ version: layout_version })!.tabs).toEqual([]);
    const full = read({ version: layout_version, active: 1, tabs: [{ root: good }, { root: good, shown: { d: "a" }, modes: { k: good, broken: 1 } }, { root: good, shown: { d: 1 } }], defaults: { a: good, b: 2 } })!;
    expect(full.active).toBe(1);
    expect(full.tabs).toHaveLength(3);
    expect(full.tabs[1].shown).toEqual({ d: "a" });
    expect(Object.keys(full.tabs[1].modes!)).toEqual(["k"]);
    expect(full.tabs[2].shown).toBeUndefined();
    expect(Object.keys(full.defaults)).toEqual(["a"]);
    for (const active of [-1, 3, "1"]) {
      expect(read({ version: layout_version, active, tabs: [{ root: good }] })!.active).toBe(0);
    }
  });
});

describe("the tabs of a workspace", () => {
  const two = addTab(addTab(emptyWorkspace(), makeTile("sim:a", "s", "trace")), makeTile("sim:b", "", "trace"));
  it("keeps the last tab, and the active one in range", () => {
    expect(closeTab(two, 1).active).toBe(0);
    expect(closeTab(closeTab(two, 1), 0).tabs).toHaveLength(1);
  });
  it("drops the tabs that show nothing of a device without plots", () => {
    expect(dropBlankTabs(two, "sim:b").tabs).toHaveLength(1);
    expect(dropBlankTabs(two, "sim:a")).toBe(two);
  });
  it("replaces the active tab's root", () => {
    const root = makeTile("sim:a", "s", "trace");
    expect(withRoot(two, root).tabs[1].root).toBe(root);
    expect(withRoot(two, two.tabs[1].root)).toBe(two);
  });
});
