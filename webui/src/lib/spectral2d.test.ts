import { describe, expect, it } from "vitest";
import type { SchemaJson } from "./panel";
import { devTraces } from "./measure";
import { colorHits, colorLevels, hitRange, isImage, traceStreamFor } from "./spectral2d";
import { kindSignature, offersOf, startPreset } from "./views";
import { palettes } from "./waterfall";

const spectrum = { id: "spectrum", channels: ["trace[1]", "trace[2]"], group: "spectrum" };
const persistence = { id: "persistence", channels: ["persistence"], group: "spectrum", y_unit: "dBm" };
const spectrogram = { id: "spectrogram", channels: ["spectrogram"], group: "spectrum", y_unit: "s" };
const dpx: SchemaJson = { streams: [spectrum, persistence, spectrogram] };

describe("two-dimensional streams", () => {
  it("offers each image its own view and the trace views only to the one-dimensional stream", () => {
    expect(isImage(persistence)).toBe(true);
    expect(offersOf(dpx)).toEqual([
      { stream: "persistence", view: "persistence" },
      { stream: "spectrogram", view: "spectrogram" },
      { stream: "spectrum", view: "trace" },
      { stream: "spectrum", view: "waterfall" },
    ]);
    expect(traceStreamFor(dpx, persistence)).toBe(spectrum);
    expect(traceStreamFor({ streams: [persistence] }, persistence)).toBeUndefined();
  });

  it("starts stacked with a spectrogram, with one tile without, and names images in the device kind", () => {
    expect(startPreset(dpx)).toBe("2v");
    expect(startPreset({ streams: [spectrum, persistence] })).toBe("1");
    expect(kindSignature(dpx)).not.toBe(kindSignature({ streams: [spectrum] }));
  });
});

describe("the colours", () => {
  const turbo = palettes.turbo;
  it("holds the hit scale until a frame passes it", () => {
    const first = hitRange([0, 3, 12], null);
    expect(first).toEqual({ min: 0, max: 15 });
    expect(hitRange([0, 7], first)).toBe(first);
    expect(hitRange([0, 743], first)).toEqual({ min: 0, max: 800 });
    expect(hitRange([0, 0], null).max).toBeGreaterThan(0);
  });

  it("leaves cells without a hit transparent and colours the rest on a logarithmic scale", () => {
    const pixels = new Uint32Array(4);
    colorHits([0, 1, 31, 1000], pixels, { min: 0, max: 1000 }, turbo);
    expect(pixels[0]).toBe(0);
    expect(pixels[1]).not.toBe(0);
    // log1p(31) is half of log1p(1000): the middle of the palette.
    expect(pixels[2]).toBe(turbo[128]);
    expect(pixels[3]).toBe(turbo[255]);
    colorHits([1, 5, 6, 2000], pixels, { min: 5, max: 1000 }, turbo);
    expect([...pixels.slice(0, 2)]).toEqual([0, 0]);
    expect(pixels[3]).toBe(turbo[255]);
  });

  it("colours a level image row by row", () => {
    const pixels = new Uint32Array(4);
    colorLevels(Float32Array.of(-100, 0, 0, -100), 2, pixels, { min: -100, max: 0 }, turbo);
    expect([...pixels]).toEqual([turbo[0], turbo[255], turbo[255], turbo[0]]);
  });
});

describe("device traces of a schema whose traces state only their mode", () => {
  it("takes every trace, not only the first", () => {
    const schema: SchemaJson = { parameters: [1, 2, 3].map((n) => ({ id: `trace[${n}].mode`, tag: "spectrum.trace_mode", type: "choice" })) };
    expect(devTraces(schema, ["trace[1]", "trace[2]", "trace[3]"]).map((trace) => trace.number)).toEqual([1, 2, 3]);
  });
});
