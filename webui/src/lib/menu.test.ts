import { levelsOfChannel } from "./plot";
import { describe, expect, it } from "vitest";
import { deltaMarker, nextPeakX, plotMenu, type Hit, type MenuContext } from "./menu";
import type { MarkerSetting } from "./measure";

const center = { id: "center" };
// peaks at x 1 (-10 dB), 3 (-20 dB) and a ripple of 1 dB at 5
const trace = { xs: [0, 1, 2, 3, 4, 5, 6], levels: [-50, -10, -50, -20, -40, -39, -50] };

function context(patch: Partial<MenuContext> = {}): MenuContext & { sent: MarkerSetting[][]; written: [string, number][] } {
  const sent: MarkerSetting[][] = [];
  const written: [string, number][] = [];
  return {
    x: 100,
    hit: null,
    markers: [],
    activeId: "",
    excursion: 6,
    xUnit: "Hz",
    center,
    start: { id: "start" },
    stop: { id: "stop" },
    refLevel: { id: "ref" },
    setMarkers: (markers) => sent.push(markers),
    write: (parameter, value) => written.push([parameter.id, value]),
    sent,
    written,
    ...patch,
  };
}

const labels = (held: MenuContext) => plotMenu(held).map((item) => item.label);
const run = (held: MenuContext, label: string) => plotMenu(held).find((item) => item.label === label)!.run();
const marked: MarkerSetting[] = [{ id: "M1", kind: "peak" }];
const on = (patch: Partial<Hit> = {}): Hit => ({ id: "M1", x: 1, level: -10, trace, ...patch });

describe("plotMenu on empty plot", () => {
  it("offers what concerns the pointer's x, in groups", () => {
    expect(labels(context())).toEqual(["Add marker here", "Add peak marker", "Center here", "Set start here", "Set stop here"]);
    let reset = false;
    const held = context({ markers: marked, activeId: "M1", resetZoom: () => (reset = true) });
    expect(labels(held)).toEqual(["Add marker here", "Add peak marker", "Delta marker here from M1", "Center here", "Set start here", "Set stop here", "Remove all markers", "Reset zoom"]);
    expect(plotMenu(held).filter((item) => item.separator === true).map((item) => item.label)).toEqual(["Center here", "Remove all markers"]);
    run(held, "Reset zoom");
    expect(reset).toBe(true);
  });
  it("tunes a receiver and takes a frequency into its peak list", () => {
    const added: number[] = [];
    const held = context({ receiver: { id: "receiver.frequency" }, addPeak: (x) => added.push(x) });
    run(held, "Tune receiver here");
    run(held, "Add to peak list");
    expect(held.written).toEqual([["receiver.frequency", 100]]);
    expect(added).toEqual([100]);
  });

  it("writes only on a frequency axis and only what the schema has", () => {
    expect(labels(context({ xUnit: "s" }))).toEqual(["Add marker here", "Add peak marker"]);
    expect(labels(context({ center: undefined, start: undefined }))).toEqual(["Add marker here", "Add peak marker", "Set stop here"]);
    expect(labels(context({ markers: null, x: null }))).toEqual([]);
    const held = context();
    run(held, "Set start here");
    expect(held.written).toEqual([["start", 100]]);
  });

  it("adds markers on the plot's channel and trace", () => {
    const held = context({ markers: marked, activeId: "M1", channel: "s11", traceNo: 2 });
    for (const label of ["Add marker here", "Add peak marker", "Delta marker here from M1", "Remove all markers"]) {
      run(held, label);
    }
    expect(held.sent[0][1]).toMatchObject({ id: "M2", kind: "x", x: 100, channel: "s11", trace_no: 2 });
    expect(held.sent[1]).toEqual([marked[0], expect.objectContaining({ id: "M2", kind: "peak", channel: "s11", trace_no: 2 })]);
    expect(held.sent[2][1]).toMatchObject({ kind: "x", x: 100, reference: "M1" });
    expect(held.sent[3]).toEqual([]);
    const plain = context({ markers: [] });
    run(plain, "Add peak marker");
    expect(Object.keys(plain.sent[0][0])).not.toContain("channel");
    expect(Object.keys(plain.sent[0][0])).not.toContain("trace_no");
  });
});

describe("plotMenu on a marker", () => {
  it("offers what concerns the marker and no new one here", () => {
    const held = context({ markers: marked, activeId: "M1", hit: on(), resetZoom: () => undefined });
    expect(labels(held)).toEqual(["Marker → center", "Marker → reference level", "Next peak right", "Set to peak", "Delta marker from this one", "Remove M1"]);
    expect(labels(context({ markers: marked, hit: on({ x: 3 }) }))).toContain("Next peak left");
    const delta: MarkerSetting[] = [{ id: "M1", kind: "peak" }, { id: "M2", kind: "x", x: 3, reference: "M1" }];
    expect(labels(context({ markers: delta, hit: on({ id: "M2" }) }))).toContain("Clear delta");
    expect(labels(context({ markers: marked, hit: on({ level: null, trace: null }) }))).toEqual(["Marker → center", "Set to peak", "Delta marker from this one", "Remove M1"]);
  });

  it("writes the marker's x and level", () => {
    const held = context({ markers: marked, hit: on() });
    run(held, "Marker → center");
    run(held, "Marker → reference level");
    expect(held.written).toEqual([["center", 1], ["ref", -10]]);
  });

  it("moves this marker to the next peak, keeping its memory, and adds no other", () => {
    const memory: MarkerSetting[] = [{ id: "M1", kind: "peak", memory: 2, trace_no: 2 }];
    const held = context({ markers: memory, hit: on() });
    run(held, "Next peak right");
    expect(held.sent[0]).toEqual([{ id: "M1", kind: "x", x: 3, memory: 2, trace_no: 2 }]);
    run(held, "Set to peak");
    run(held, "Delta marker from this one");
    run(held, "Remove M1");
    expect(held.sent[1]).toEqual([{ id: "M1", kind: "peak", track: true, memory: 2, trace_no: 2 }]);
    expect(held.sent[2][1]).toEqual({ id: "M2", kind: "peak", reference: "M1", memory: 2, trace_no: 2 });
    expect(held.sent[3]).toEqual([]);
  });
});

describe("nextPeakX", () => {
  it("finds the nearest peak beside an x that stands out by the excursion", () => {
    expect(nextPeakX(trace, 1, 6, false)).toBe(3);
    expect(nextPeakX(trace, 3, 6, true)).toBe(1);
    expect(nextPeakX(trace, 3, 6, false)).toBeNull();
    expect(nextPeakX(trace, 3, 0.5, false)).toBe(5);
    expect(nextPeakX(trace, 1, 6, true)).toBeNull();
  });

  it("reads watts and complex channels in dB", () => {
    expect(Array.from(levelsOfChannel({ id: "a", unit: "W", complex: false, values: new Float32Array([1, 10]) }))).toEqual([0, 10]);
    expect(Array.from(levelsOfChannel({ id: "a", unit: "", complex: true, values: new Float32Array([1, 0, 0, 10]) }))).toEqual([0, 20]);
  });

  it("puts a delta marker on its reference's channel", () => {
    expect(deltaMarker([{ id: "M1", kind: "x", x: 1, channel: "s21" }], "M1")[1]).toEqual({ id: "M2", kind: "peak", reference: "M1", channel: "s21" });
  });
});
