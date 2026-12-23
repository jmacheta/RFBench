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
