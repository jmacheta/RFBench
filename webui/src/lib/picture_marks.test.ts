import { beforeAll, describe, expect, it, vi } from "vitest";

vi.stubGlobal("window", { matchMedia: () => ({ matches: false }), devicePixelRatio: 3 });

import { resultFacts } from "./picture";
import { Page } from "./picture_page";
import type { DecodedFrame } from "./protocol";
import type { VnaScene } from "./vna_scene";
import { drawLimitArt, drawTimeArt } from "./vna_layers";

beforeAll(() => {
  vi.stubGlobal("document", { documentElement: {}, createElement: () => ({ getContext: () => ({ measureText: (text: string) => ({ width: 10 * text.length }) }) }) });
  vi.stubGlobal("getComputedStyle", () => ({ getPropertyValue: (name: string) => (name === "--accent" ? "#123456" : "") }));
});

/** Records the width and colour of every stroke. */
function plot(): { u: never; strokes: [number, string][] } {
  const strokes: [number, string][] = [];
  const ctx: Record<string, unknown> = { lineWidth: 1, strokeStyle: "" };
  const calls: Record<string, unknown> = { stroke: () => strokes.push([ctx.lineWidth as number, ctx.strokeStyle as string]), measureText: () => ({ width: 1 }) };
  const proxy = new Proxy(ctx, { get: (target, key: string) => (key in target ? target[key] : (calls[key] ?? (() => undefined))) });
  return { u: { ctx: proxy, bbox: { left: 0, top: 0, width: 100, height: 100 }, valToPos: (value: number) => value } as never, strokes };
}

describe("what a PNG says and draws", () => {
  it("shows a failed result as a failure, not as a warning", () => {
    const frame = { header: { x: { unit: "Hz", start: 0, stop: 10, count: 11 }, measure: { measurement: { id: "m", label: "Power", unit: "dBm", value: 1, passed: false, warnings: [], rows: [], art: {} } } } } as unknown as DecodedFrame;
    expect(resultFacts(frame)[0]).toMatchObject({ fail: true });
    expect(resultFacts(frame)[0].warn).toBeFalsy();
  });

  it("scales the lines of the gate, the faults and the ripple bands, the gate in the theme's colour", () => {
    const gate = plot();
    drawTimeArt(gate.u, { gateArt: { start: 10, stop: 20, notch: false }, faultArt: [{ x: 30, label: "F1" }] } as unknown as VnaScene, false);
    expect(gate.strokes.map(([width]) => width)).toEqual([3, 3]);
    expect(gate.strokes[0][1]).toBe("#123456");
    const ripple = plot();
    drawLimitArt(ripple.u, { limitArt: [], xValues: new Float64Array(), rippleArt: [{ id: "R", label: "R", bands: [{ from: 1, to: 2, passed: true }] }] } as unknown as VnaScene);
    expect(ripple.strokes.map(([width]) => width)).toEqual([3]);
  });

  it("breaks a word that is wider than the page", () => {
    const page = new Page({ width: 40, dpi: 300 } as never);
    const lines = page.lines(`see ${"x".repeat(40)} end`, 10);
    expect(lines.join("")).toContain("x".repeat(15));
    expect(lines.every((line) => line.length * 10 <= page.inner)).toBe(true);
    expect(lines.join("").replaceAll(" ", "")).toBe(`see${"x".repeat(40)}end`);
  });
});
