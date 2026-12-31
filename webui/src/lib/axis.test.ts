import type { JsonValue } from "./panel";
import { describe, expect, it } from "vitest";
import { axisSetting, drawClipSigns, holdRange, levelRange, niceRange, outside, shiftRange, withAxis, zoomRange } from "./axis";
import { defaultLevelAxis } from "./plot";
import { loadPanelPrefs, savePanelPrefs, panel_key, panel_width } from "./panel_prefs";

const data = (unit: string, values: number[]) => ({ x: new Float64Array(values.length), xUnit: "Hz", series: [{ id: "a", unit, values: Float64Array.from(values) }] });

describe("holdRange", () => {
  it("keeps the range of the first complete sweep whatever later sweeps hold", () => {
    expect(holdRange("t1:y", "a", true, () => ({ min: 0, max: 10 }))).toEqual({ min: 0, max: 10 });
    expect(holdRange("t1:y", "a", true, () => ({ min: -50, max: 90 }))).toEqual({ min: 0, max: 10 });
  });
  it("stands in with one partial fit and settles once on the first complete sweep", () => {
    expect(holdRange("t2:y", "a", false, () => ({ min: 1, max: 2 }))).toEqual({ min: 1, max: 2 });
    expect(holdRange("t2:y", "a", false, () => ({ min: 3, max: 4 }))).toEqual({ min: 1, max: 2 });
    expect(holdRange("t2:y", "a", true, () => ({ min: 5, max: 6 }))).toEqual({ min: 5, max: 6 });
    expect(holdRange("t2:y", "a", true, () => ({ min: 7, max: 8 }))).toEqual({ min: 5, max: 6 });
    expect(holdRange("t2:y", "a", false, () => ({ min: 7, max: 8 }))).toEqual({ min: 5, max: 6 });
  });
  it("fits anew when what is shown changes, and keeps nothing without a value", () => {
    expect(holdRange("t3:y", "a", true, () => null)).toBeNull();
    expect(holdRange("t3:y", "a", true, () => ({ min: 0, max: 1 }))).toEqual({ min: 0, max: 1 });
    expect(holdRange("t3:y", "b", true, () => ({ min: 0, max: 2 }))).toEqual({ min: 0, max: 2 });
  });
});

describe("default ranges", () => {
  it("gives a noise spectrum in dBm 100 dB with headroom, a ratio 40 dB, other units their values", () => {
    expect(defaultLevelAxis(data("dBm", [-90, -80]))).toEqual({ min: -90, max: 10 });
    expect(defaultLevelAxis(data("dB", [-0.1, 0.1]))).toEqual({ min: -30, max: 10 });
    expect(defaultLevelAxis(data("V", [0, 0.0009]))).toEqual({ min: 0, max: 0.001 });
    expect(defaultLevelAxis(data("dBm", [NaN]))).toBeNull();
  });
  it("leaves the room above the noise of a spectrum's first sweep", () => {
    expect(defaultLevelAxis(data("dBm", [-97, -78]))).toEqual({ min: -100, max: 0 });
  });
  it("reaches down to data lower than the span and rounds in 1-2-5 steps", () => {
    expect(levelRange(-130, -12, 100)).toEqual({ min: -130, max: 0 });
    expect(niceRange({ min: 3, max: 47 })).toEqual({ min: 0, max: 50 });
    expect(niceRange({ min: 5, max: 5 })).toEqual({ min: 5, max: 6 });
  });
});

describe("manual ranges", () => {
  it("reads a stored range only in its own unit", () => {
    const ranges = withAxis({}, "y", { min: -10, max: 5 }, "dB");
    expect(axisSetting({ ranges }, "y", "dB")).toEqual({ min: -10, max: 5 });
    expect(axisSetting({ ranges }, "y", "dBm")).toBeNull();
    expect(axisSetting({ ranges: withAxis({ ranges }, "y", "auto") }, "y", "dB")).toBe("auto");
    expect(withAxis({ ranges }, "y", null)).toEqual({});
  });
  it("zooms about the pointer and moves", () => {
    expect(zoomRange({ min: 0, max: 10 }, 0.5, 1)).toEqual({ min: 5, max: 10 });
    expect(shiftRange({ min: 0, max: 10 }, -0.1)).toEqual({ min: -1, max: 9 });
  });
});

describe("clip signs", () => {
  it("names the sides data leaves a range on", () => {
    expect(outside([1, null, NaN, 11], { min: 0, max: 10 })).toEqual({ above: true, below: false });
    const calls: string[] = [];
    const ctx = new Proxy({}, { get: (_t, name) => () => calls.push(String(name)), set: () => true }) as unknown as CanvasRenderingContext2D;
    const plot = { ctx, data: [[1], [-5]], series: [{}, { scale: "y" }], scales: { y: { min: 0, max: 10 } }, bbox: { left: 0, top: 0, width: 10, height: 10 } };
    (globalThis as { window?: unknown }).window ??= { devicePixelRatio: 1 };
    expect(drawClipSigns(plot, "#000")).toBe("below");
    expect(calls.filter((call) => call === "fill")).toHaveLength(1);
  });
});

describe("panel preferences", () => {
  const storage = (text: string | null) => ({ getItem: (key: string) => (key === panel_key ? text : null) });
  it("defaults on a missing or broken entry and clamps the width", () => {
    expect(loadPanelPrefs(storage(null))).toEqual({ open: true, width: panel_width.initial, folds: {} });
    expect(loadPanelPrefs(storage("{"))).toEqual({ open: true, width: panel_width.initial, folds: {} });
    expect(loadPanelPrefs(storage(JSON.stringify({ open: false, width: 9000, folds: { a: true, b: 1 } })))).toEqual({ open: false, width: panel_width.max, folds: { a: true } });
  });

  it("stores what it is given and ignores a storage that refuses", () => {
    const written: string[] = [];
    const prefs = { open: false, width: 400, folds: { a: false } };
    savePanelPrefs(prefs, { setItem: (key, value) => written.push(key, value) });
    expect(loadPanelPrefs(storage(written[1]))).toEqual(prefs);
    expect(written[0]).toBe(panel_key);
    expect(() => savePanelPrefs(prefs, { setItem: () => { throw new Error("quota"); } })).not.toThrow();
  });
});

describe("a stored range that is no range", () => {
  it("is ignored, whatever stands there", () => {
    expect(axisSetting({}, "y", "dB")).toBeNull();
    for (const entry of <JsonValue[]>[null, 3, "x", [0, 1], {}, { min: 0, unit: "dB" }, { max: 1, unit: "dB" }, { min: "0", max: 1, unit: "dB" }, { min: 0, max: "1", unit: "dB" }, { min: 1, max: 1, unit: "dB" }, { min: 2, max: 1, unit: "dB" }]) {
      expect(axisSetting({ ranges: { y: entry } }, "y", "dB"), JSON.stringify(entry)).toBeNull();
    }
  });
  it("changes one axis and keeps the others", () => {
    const one = withAxis({}, "y", { min: 0, max: 1 }, "V");
    const two = withAxis({ ranges: one }, "y2", { min: -1, max: 1 });
    expect(two).toEqual({ y: { min: 0, max: 1, unit: "V" }, y2: { min: -1, max: 1, unit: "" } });
    expect(withAxis({ ranges: two }, "y2", null)).toEqual(one);
  });
});

describe("1-2-5 steps and zooming", () => {
  it("steps by the next of 1, 2, 5 and 10 at or above a fifth of the range", () => {
    expect(niceRange({ min: 0, max: 5 })).toEqual({ min: 0, max: 5 }); // step 1
    expect(niceRange({ min: 1, max: 11 })).toEqual({ min: 0, max: 12 }); // step 2
    expect(niceRange({ min: 1, max: 26 })).toEqual({ min: 0, max: 30 }); // step 5
    expect(niceRange({ min: 1, max: 51 })).toEqual({ min: 0, max: 60 }); // step 10
    expect(niceRange({ min: -47, max: -3 })).toEqual({ min: -50, max: 0 });
    expect(niceRange({ min: 0, max: 0 })).toEqual({ min: 0, max: 0.2 });
  });
  it("keeps the value under the pointer and scales a range that does not start at zero", () => {
    expect(zoomRange({ min: 10, max: 30 }, 2, 0.25)).toEqual({ min: 5, max: 45 });
    expect(shiftRange({ min: 10, max: 30 }, 0.5)).toEqual({ min: 20, max: 40 });
  });
  it("looks only at the part of the data it is given, and sees equality as inside", () => {
    expect(outside([-5, 0, 10, 20], { min: 0, max: 10 }, 1, 2)).toEqual({ above: false, below: false });
    expect(outside([-5, 0, 10, 20], { min: 0, max: 10 })).toEqual({ above: true, below: true });
  });
});

describe("clip signs on both axes", () => {
  const plot = (data: number[][], series: { scale?: string }[], scales: Record<string, { min?: number; max?: number }>) => {
    const path: [string, ...number[]][] = [];
    const ctx = new Proxy({}, { get: (_t, name) => (...values: number[]) => path.push([String(name), ...values]), set: () => true }) as unknown as CanvasRenderingContext2D;
    return { path, u: { ctx, data, series, scales, bbox: { left: 100, top: 50, width: 200, height: 80 } } };
  };
  it("points up at the top and down at the bottom, at the left for y and the right for y2", () => {
    (globalThis as { window?: unknown }).window ??= { devicePixelRatio: 1 };
    const { path, u } = plot([[0, 1], [20, 20], [-20, -20]], [{}, {}, { scale: "y2" }], { y: { min: 0, max: 10 }, y2: { min: 0, max: 10 } });
    expect(drawClipSigns(u, "#000")).toBe("above below");
    const points = path.filter(([name]) => name === "moveTo" || name === "lineTo");
    // the tip on the edge of the plot area, the base a triangle's height inside it
    expect(points.slice(0, 3)).toEqual([["moveTo", 106, 50], ["lineTo", 110.8, 56], ["lineTo", 101.2, 56]]);
    expect(points.slice(3)).toEqual([["moveTo", 294, 130], ["lineTo", 298.8, 124], ["lineTo", 289.2, 124]]);
    expect(path[0][0]).toBe("save");
    expect(path.at(-1)?.[0]).toBe("restore");
  });
  it("says nothing about a point beside the zoomed window", () => {
    const { u } = plot([[0, 1, 2], [20, 5, 5]], [{}, {}], { x: { min: 1, max: 2 }, y: { min: 0, max: 10 } });
    expect(drawClipSigns(u, "#000")).toBe("");
  });
  it("marks nothing for an axis without a range and nothing for the x values", () => {
    const { path, u } = plot([[-100, 100], [5, 5]], [{}, {}], { y: { min: 0, max: 10 }, y2: {} });
    expect(drawClipSigns(u, "#000")).toBe("");
    expect(path.filter(([name]) => name === "fill")).toHaveLength(0);
  });
});
