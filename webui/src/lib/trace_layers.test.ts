import type uPlot from "uplot";
import { beforeAll, describe, expect, it, vi } from "vitest";
import { drawArt, drawMarkers } from "./trace_layers";

beforeAll(() => {
  vi.stubGlobal("window", { devicePixelRatio: 1 });
  vi.stubGlobal("document", { documentElement: {} });
  vi.stubGlobal("getComputedStyle", () => ({ getPropertyValue: () => "" }));
});

/** A plot area of 100..300 px over x 0..10. */
function plot(): { u: uPlot; calls: string[] } {
  const calls: string[] = [];
  const ctx = new Proxy({}, { get: (_t, name) => () => calls.push(String(name)), set: () => true });
  const u = { ctx, bbox: { left: 100, top: 0, width: 200, height: 100 }, valToPos: (value: number, scale: string) => (scale === "x" ? 100 + 20 * value : value) } as unknown as uPlot;
  return { u, calls };
}

describe("what a zoom leaves outside", () => {
  it("draws no marker beside the plot area", () => {
    const outside = plot();
    drawMarkers(outside.u, [{ id: "M1", x: -5, y: 50 }, { id: "M2", x: 15, y: 50 }], []);
    expect(outside.calls).not.toContain("fillText");
    const inside = plot();
    drawMarkers(inside.u, [{ id: "M1", x: 5, y: 50 }], []);
    expect(inside.calls).toContain("fillText");
  });

  it("clips the art of a measurement before any of it is drawn", () => {
    const { u, calls } = plot();
    drawArt(u, { bands: [{ from: -5, to: 2 }], lines: [], marks: [] });
    expect(calls.indexOf("clip")).toBeLessThan(calls.indexOf("fillRect"));
    expect(calls).toContain("clip");
  });
});
