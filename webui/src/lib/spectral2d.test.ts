import { describe, expect, it } from "vitest";
import type { SchemaJson } from "./panel";
import { colorHits, colorLevels, hitRange, isImage, traceCorrections, traceStreamFor } from "./spectral2d";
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
      { stream: "spectrum", view: "phase_noise" },
      { stream: "spectrum", view: "trend" },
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

describe("the edges of the two-dimensional views", () => {
  it("draws over an image the spectrum of its group, not a stream without channels or an image", () => {
    const empty = { id: "none", channels: [], group: "spectrum" };
    const other = { id: "other", channels: ["a"], group: "x" };
    expect(traceStreamFor({ streams: [empty, persistence, other, spectrum] }, persistence)).toBe(spectrum);
    expect(traceStreamFor({ streams: [empty, other] }, persistence)).toBe(other);
  });
  it("keeps the colour scale until a cell goes past it", () => {
    const held = hitRange(Float64Array.from([3, 7]), null);
    expect(held).toEqual({ min: 0, max: 8 });
    expect(hitRange(Float64Array.from([8]), held)).toBe(held);
    expect(hitRange(Float64Array.from([2]), held)).toBe(held);
    expect(hitRange(Float64Array.from([9]), held).max).toBeGreaterThan(8);
    expect(hitRange(Float64Array.from([0, 0]), null)).toEqual({ min: 0, max: 1 });
  });
  it("counts the colours from the bottom of a raised scale", () => {
    const colors = Uint32Array.from({ length: 256 }, (_, index) => index + 1);
    const pixels = new Uint32Array(4);
    colorHits(Float64Array.from([5, 10, 110, 200]), pixels, { min: 10, max: 110 }, colors);
    expect([...pixels]).toEqual([0, 0, 256, 256]);
    colorHits(Float64Array.from([20]), pixels, { min: 10, max: 110 }, colors);
    expect(pixels[0]).toBe(1 + Math.round((Math.log1p(10) / Math.log1p(100)) * 255));
  });
  it("colours a level image row by row, leaving a short last row", () => {
    const colors = Uint32Array.from({ length: 256 }, (_, index) => index + 1);
    const pixels = new Uint32Array(5);
    colorLevels(Float32Array.from([0, 10, 0, 10, 10]), 2, pixels, { min: 0, max: 10 }, colors);
    expect([...pixels]).toEqual([1, 256, 1, 256, 0]);
  });
});

describe("what a trace gets and its image does not", () => {
  const image = { id: "spectrogram", y_unit: "s", group: "rx" };
  const schema = { parameters: [], streams: [{ id: "other" }, { id: "spectrum", group: "rx" }, image] };

  it("is the level offset and the transducers of the trace stream of its group", () => {
    const of = (id: string) => (id === "spectrum" ? { level_offset: 20, transducers: [{ enabled: false }, {}] } : {});
    expect(traceCorrections(schema, image, of)).toEqual({ offset: 20, transducers: true });
    expect(traceCorrections(schema, image, () => ({ transducers: [{ enabled: false }] }))).toEqual({ offset: 0, transducers: false });
    expect(traceCorrections({ parameters: [], streams: [image] }, image, of)).toEqual({ offset: 0, transducers: false });
  });
});
