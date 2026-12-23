import { describe, expect, it } from "vitest";
import { axisSetting, drawClipSigns, holdRange, levelRange, niceRange, outside, shiftRange, withAxis, zoomRange } from "./axis";
import { defaultLevelAxis } from "./plot";
import { loadPanelPrefs, panel_key, panel_width } from "./panel_prefs";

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
    expect(loadPanelPrefs(storage(null))).toEqual({ pinned: false, width: panel_width.initial, collapsed: [] });
    expect(loadPanelPrefs(storage("{"))).toEqual({ pinned: false, width: panel_width.initial, collapsed: [] });
    expect(loadPanelPrefs(storage(JSON.stringify({ pinned: true, width: 9000, collapsed: ["a", 1] })))).toEqual({ pinned: true, width: panel_width.max, collapsed: ["a"] });
  });
});
