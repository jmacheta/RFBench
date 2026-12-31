import { describe, expect, it } from "vitest";
import type { StreamSettings } from "./measure";
import type { DecodedFrame } from "./protocol";
import { vnaScene, type VnaInput } from "./vna_scene";

const frame = {
  header: { x: { unit: "Hz", start: 1e9, stop: 3e9, count: 3 }, channels: [], info: {}, provenance: {}, complete: true },
  channels: [{ id: "s11", unit: "", complex: true, values: Float32Array.from([1, 0, 0.1, 0, 1, 0]) }],
} as unknown as DecodedFrame;

const input: VnaInput = {
  frame,
  format: "logmag",
  unwrap: false,
  timeDistance: false,
  timeDb: false,
  channels: ["s11"],
  shown: ["s11"],
  settings: { traces: [{ id: 1, source: "s11" }], markers: [], limits: [{ id: "top", format: "logmag", points: [{ x: 1e9, y: -10 }, { x: 3e9, y: -10 }] }], ripple: [] } as unknown as StreamSettings,
  hidden: [],
  memories: [],
  lineShown: () => true,
  readouts: [{ id: "M1", found: true, x: 2e9, channel: "s11" } as never, { id: "M2", found: true, x: 2e9, channel: "s21" } as never],
};

describe("what an S-parameter plot shows of a frame", () => {
  it("draws the tile's channel in dB on a scaled frequency axis, with its markers", () => {
    const scene = vnaScene(input);
    expect(scene.xUnit).toBe("GHz");
    expect([...scene.xValues]).toEqual([1, 2, 3]);
    expect(scene.lines.map((line) => [line.label, line.unit, Math.round(line.values[1])])).toEqual([["S11", "dB", -20]]);
    expect(scene.markerPoints).toEqual([{ id: "M1", x: 2 }]);
    expect(scene.units).toEqual({ y: "dB", y2: "" });
    expect(scene.fit().y).toEqual({ min: -30, max: 10 }); // at least 40 dB
  });
  it("leaves a hidden limit line out", () => {
    expect(vnaScene(input).limitArt.map((line) => line.id)).toEqual(["top"]);
    expect(vnaScene({ ...input, lineShown: () => false }).limitArt).toEqual([]);
  });
  it("draws a relative limit line at the server's shift, and not without one", () => {
    const settings = { ...input.settings, limits: [{ id: "rel", relative: true, reference: "M1", points: [{ x: -1e9, y: -3 }, { x: 1e9, y: -3 }] }] } as unknown as StreamSettings;
    const shifted = { ...frame, header: { ...frame.header, measure: { limits: { lines: [{ id: "rel", shift: [2e9, -20] }] } } } } as unknown as DecodedFrame;
    expect(vnaScene({ ...input, settings, frame: shifted }).limitArt.map((line) => line.values)).toEqual([[-23, -23, -23]]);
    expect(vnaScene({ ...input, settings }).limitArt).toEqual([]);
  });
});
