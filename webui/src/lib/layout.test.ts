import { describe, expect, it } from "vitest";
import {
  followMode,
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
  type LayoutNode,
  type Split,
  type Tile,
} from "./layout";

const offers = [
  { stream: "s", view: "trace" },
  { stream: "s", view: "waterfall" },
];

/** The (view) of every tile in reading order. */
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

describe("followMode", () => {
  const vna = [{ stream: "s_parameters", view: "vna_logmag" }, { stream: "s_parameters", view: "vna_smith" }];
  const spectrum = [{ stream: "spectrum", view: "trace" }];
  const one = () => makeTile("a", "spectrum", "trace");

  it("shows one spectrum plot for four VNA plots, leaves another device and brings each mode's layout back", () => {
    const other = makeTile("b", "rx", "trace");
    const four = applyPreset("2x2", "a", vna);
    const start = { name: "", root: replaceTile(four, tilesOf(four)[3].id, other) };
    const first = followMode(start, "a", vna, one)!;
    expect(first.root).toBe(start.root);
    expect(followMode(first, "a", vna, one)).toBeNull();
    const sa = followMode(first, "a", spectrum, one)!;
    expect(tilesOf(sa.root).map((tile) => [tile.device, tile.stream])).toEqual([["a", "spectrum"], ["b", "rx"]]);
    // A reload gives every tile a new id; the arrangement still comes back.
    const reloaded = parseWorkspace(serialiseWorkspace({ version: layout_version, tabs: [sa], active: 0, defaults: {} }))!.tabs[0];
    const back = followMode(reloaded, "a", vna, one)!;
    expect(tilesOf(back.root).map((tile) => [tile.device, tile.view])).toEqual(tilesOf(start.root).map((tile) => [tile.device, tile.view]));
    expect(tilesOf(back.root)[3].id).toBe(tilesOf(reloaded.root)[1].id);
  });

  it("replaces a stored tree of another mode that has no record, and records a fitting one", () => {
    const stored = { name: "", root: applyPreset("2x2", "a", vna) };
    expect(tilesOf(followMode(stored, "a", spectrum, one)!.root)).toHaveLength(1);
    expect(followMode(stored, "c", spectrum, one)).toBeNull();
  });
});

describe("tabs", () => {
  it("names a tab by its own name or by its devices", () => {
    const names = (device: string): string => `name of ${device}`;
    const root = makeSplit("row", [makeTile("a", "s", "trace"), makeTile("b", "s", "trace"), makeTile("a", "s", "waterfall")]);
    expect(tabTitle({ name: "", root }, names)).toBe("name of a + name of b");
    expect(tabTitle({ name: "Bench", root }, names)).toBe("Bench");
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
    ws.tabs[1].name = "Second";
    ws.defaults["trace:spectrum"] = applyPreset("2h", "a", offers);
    return ws;
  };
  /** The tree without ids, which a read gives fresh ones. */
  const bare = (node: LayoutNode): unknown => JSON.parse(JSON.stringify(node, (key, value) => (key === "id" ? undefined : value)));

  it("writes the version and reads the same workspace back", () => {
    const ws = sample();
    const text = serialiseWorkspace(ws);
    expect(JSON.parse(text).version).toBe(layout_version);
    const back = parseWorkspace(text);
    expect(back).not.toBeNull();
    expect(back!.active).toBe(1);
    expect(back!.tabs.map((tab) => tab.name)).toEqual(["", "Second"]);
    expect(back!.tabs.map((tab) => bare(tab.root))).toEqual(ws.tabs.map((tab) => bare(tab.root)));
    expect(bare(back!.defaults["trace:spectrum"])).toEqual(bare(ws.defaults["trace:spectrum"]));
  });
  it("refuses text that is not a workspace, has no version or comes from a newer version", () => {
    expect(parseWorkspace("not json")).toBeNull();
    expect(parseWorkspace("[]")).toBeNull();
    expect(parseWorkspace(JSON.stringify({ tabs: [] }))).toBeNull();
    expect(parseWorkspace(JSON.stringify({ version: layout_version + 1, tabs: [] }))).toBeNull();
    expect(parseWorkspace(JSON.stringify({ version: 0, tabs: [] }))).toBeNull();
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
    expect(ws.tabs.map((tab) => tab.name)).toEqual(["y"]);
    expect(ws.active).toBe(0);
    expect(Object.keys(ws.defaults)).toEqual(["j"]);
  });
  it("migrates a version 1 file: its tabs named session ids and go, the saved defaults stay", () => {
    const tile = { t: "tile", device: "d1", stream: "s", view: "trace", settings: {} };
    const ws = parseWorkspace(JSON.stringify({ version: 1, active: 1, tabs: [{ name: "x", root: tile }], defaults: { k: tile } }))!;
    expect(ws.version).toBe(layout_version);
    expect(ws.tabs).toEqual([]);
    expect(Object.keys(ws.defaults)).toEqual(["k"]);
  });
  it("repairs sizes that do not match the children", () => {
    const good = { t: "tile", device: "a", stream: "s", view: "trace" };
    const ws = parseWorkspace(JSON.stringify({ version: layout_version, tabs: [{ name: "", root: { t: "split", dir: "row", kids: [good, good], sizes: [1] } }] }))!;
    expect((ws.tabs[0].root as Split).sizes).toEqual([1, 1]);
  });
});
