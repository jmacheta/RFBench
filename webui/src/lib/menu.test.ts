import { describe, expect, it } from "vitest";
import { plotMenu, type MenuContext } from "./menu";
import type { MarkerSetting } from "./measure";

const center = { id: "center" };

function context(patch: Partial<MenuContext> = {}): MenuContext & { sent: MarkerSetting[][]; written: number[] } {
  const sent: MarkerSetting[][] = [];
  const written: number[] = [];
  return {
    x: 100,
    hit: "",
    markers: [],
    activeId: "",
    activeX: null,
    xUnit: "Hz",
    center,
    hasControl: false,
    setMarkers: (markers) => sent.push(markers),
    write: (_parameter, value) => written.push(value),
    sent,
    written,
    ...patch,
  };
}

const labels = (held: MenuContext) => plotMenu(held).map((item) => item.label);

describe("plotMenu", () => {
  it("offers the marker entries only for what the plot holds", () => {
    expect(labels(context())).toEqual(["Add marker here", "Add peak marker", "Centre here"]);
    const marked = context({ markers: [{ id: "M1", kind: "peak" }], activeId: "M1", activeX: 50, hit: "M1" });
    expect(labels(marked)).toEqual([
      "Add marker here", "Add peak marker", "Delta marker here from M1", "Next peak left of M1", "Next peak right of M1", "Remove M1", "Remove all markers", "Centre here", "Centre on M1",
    ]);
    expect(labels(context({ markers: null, x: null }))).toEqual([]);
  });

  it("writes only on a frequency axis, disabled without control", () => {
    expect(labels(context({ xUnit: "s" }))).not.toContain("Centre here");
    expect(plotMenu(context()).find((item) => item.label === "Centre here")?.reason).toBe("take control of the device first");
    const held = context({ hasControl: true });
    const item = plotMenu(held).find((entry) => entry.label === "Centre here");
    expect(item?.reason).toBeUndefined();
    item?.run();
    expect(held.written).toEqual([100]);
  });

  it("places a delta marker with its reference to the active one", () => {
    const held = context({ markers: [{ id: "M1", kind: "peak" }], activeId: "M1" });
    plotMenu(held).find((item) => item.label === "Delta marker here from M1")?.run();
    expect(held.sent[0][1]).toEqual({ id: "M2", kind: "x", x: 100, reference: "M1" });
  });
});

describe("what a menu entry does", () => {
  const marked: MarkerSetting[] = [{ id: "M1", kind: "peak" }];
  const run = (held: ReturnType<typeof context>, label: string) => plotMenu(held).find((item) => item.label === label)!.run();

  it("adds, moves and removes markers on the plot's channel and trace", () => {
    const held = context({ markers: marked, activeId: "M1", hit: "M1", channel: "s11", traceNo: 2 });
    for (const label of ["Add marker here", "Add peak marker", "Next peak left of M1", "Next peak right of M1", "Remove M1", "Remove all markers"]) {
      run(held, label);
    }
    expect(held.sent[0][1]).toMatchObject({ id: "M2", kind: "x", x: 100, channel: "s11", trace_no: 2 });
    expect(held.sent[1]).toEqual([marked[0], expect.objectContaining({ id: "M2", kind: "peak", channel: "s11", trace_no: 2 })]);
    expect(held.sent[2][1]).toMatchObject({ kind: "peak_left", of: "M1" });
    expect(held.sent[3][1]).toMatchObject({ kind: "peak_right", of: "M1" });
    expect(held.sent.slice(4)).toEqual([[], []]);
    const plain = context({ markers: [] });
    run(plain, "Add peak marker");
    expect(Object.keys(plain.sent[0][0])).not.toContain("channel");
    expect(Object.keys(plain.sent[0][0])).not.toContain("trace_no");
  });

  it("writes the window, switches the autoscale, resets the zoom and keeps the plot's own entries last", () => {
    let on = true;
    let reset = false;
    const held = context({
      markers: marked,
      activeId: "M1",
      activeX: 50,
      start: { id: "start" } as never,
      stop: { id: "stop" } as never,
      hasControl: true,
      autoscale: { on, toggle: () => (on = false) },
      resetZoom: () => (reset = true),
      axes: [{ label: "Range", run: () => undefined }],
      exports: [{ label: "CSV", run: () => undefined }],
    });
    expect(labels(held).slice(-7)).toEqual(["Set start here", "Set stop here", "Centre on M1", "Autoscale off", "Reset zoom", "Range", "CSV"]);
    for (const label of ["Set start here", "Set stop here", "Centre on M1", "Autoscale off", "Reset zoom"]) {
      run(held, label);
    }
    expect(held.written).toEqual([100, 100, 50]);
    expect([on, reset]).toEqual([false, true]);
    expect(labels(context({ autoscale: { on: false, toggle: () => undefined } }))).toContain("Autoscale on");
    expect(labels(context({ x: null, activeId: "M1", markers: marked }))).not.toContain("Delta marker here from M1");
  });
});
