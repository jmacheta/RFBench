import { describe, expect, it } from "vitest";
import { colorIndex, colorRow, palette, palette_size, palettes, resampleMax, rows_limits, waterfallSettings, windowKey } from "./waterfall";

describe("colorIndex", () => {
  it("maps the axis bottom..top onto the whole palette", () => {
    expect(colorIndex(-120, -120, -20)).toBe(0);
    expect(colorIndex(-20, -120, -20)).toBe(palette_size - 1);
    expect(colorIndex(-70, -120, -20)).toBe(128);
  });
  it("clamps below and above the axis", () => {
    expect(colorIndex(-200, -120, -20)).toBe(0);
    expect(colorIndex(30, -120, -20)).toBe(palette_size - 1);
    expect(colorIndex(-Infinity, -120, -20)).toBe(0);
  });
  it("gives the first colour for NaN and an empty axis", () => {
    expect(colorIndex(NaN, -120, -20)).toBe(0);
    expect(colorIndex(5, 5, 5)).toBe(0);
  });
});

describe("palette", () => {
  it("has 256 opaque, distinct end colours", () => {
    expect(palette.length).toBe(256);
    expect(palette.every((color) => color >>> 24 === 255)).toBe(true);
    expect(palette[0]).not.toBe(palette[255]);
  });
});

describe("resampleMax", () => {
  it("takes the maximum of the bins in a pixel", () => {
    const out = new Float64Array(2);
    resampleMax([1, 9, 3, 4], out);
    expect(Array.from(out)).toEqual([9, 4]);
  });
  it("keeps a narrow signal when there are many more bins than pixels", () => {
    const values = new Float32Array(10001).fill(-100);
    values[4321] = -10;
    const out = new Float64Array(100);
    resampleMax(values, out);
    expect(Math.max(...out)).toBe(-10);
    expect(out.filter((level) => level === -10).length).toBe(1);
  });
  it("stretches a short trace over the pixels", () => {
    const out = new Float64Array(6);
    resampleMax([1, 2, 3], out);
    expect(Array.from(out)).toEqual([1, 1, 2, 2, 3, 3]);
  });
  it("skips NaN and gives -Infinity for a pixel without a number", () => {
    const out = new Float64Array(2);
    resampleMax([NaN, 5, NaN, NaN], out);
    expect(Array.from(out)).toEqual([5, -Infinity]);
  });
});

describe("colorRow", () => {
  it("colours each pixel by its level", () => {
    const row = new Uint32Array(3);
    colorRow(Float64Array.from([-500, -70, 500]), row, -120, -20);
    expect(Array.from(row)).toEqual([palette[0], palette[128], palette[255]]);
  });
});

describe("windowKey", () => {
  it("changes with the unit, the edges or the count, and not with the values between", () => {
    const base = windowKey("MHz", [88, 98, 108]);
    expect(windowKey("MHz", [88, 99, 108])).toBe(base);
    expect(windowKey("GHz", [88, 98, 108])).not.toBe(base);
    expect(windowKey("MHz", [78, 98, 118])).not.toBe(base);
    expect(windowKey("MHz", [88, 93, 98, 108])).not.toBe(base);
  });
});

describe("waterfallSettings", () => {
  it("defaults: follow the level axis, floor -120, ceiling -20, turbo, 300 rows", () => {
    expect(waterfallSettings({})).toEqual({ follow: true, floor: -120, ceiling: -20, palette: "turbo", rows: 300 });
  });
  it("reads what is set and clamps the rows", () => {
    const set = waterfallSettings({ follow: false, floor: -90, ceiling: -10, palette: "gray", rows: 5000 });
    expect(set).toEqual({ follow: false, floor: -90, ceiling: -10, palette: "gray", rows: rows_limits.max });
    expect(waterfallSettings({ rows: 1 }).rows).toBe(rows_limits.min);
  });
  it("ignores wrong types, an unknown palette and a ceiling not above the floor", () => {
    expect(waterfallSettings({ floor: "x", palette: "nope", rows: "many" })).toMatchObject({ floor: -120, palette: "turbo", rows: 300 });
    expect(waterfallSettings({ floor: -10, ceiling: -30 }).ceiling).toBe(-9);
  });
});

describe("palettes", () => {
  it("are 256 opaque entries with different end colours", () => {
    for (const colors of Object.values(palettes)) {
      expect(colors.length).toBe(256);
      expect(colors.every((color) => color >>> 24 === 255)).toBe(true);
      expect(colors[0]).not.toBe(colors[255]);
    }
  });
  it("colour a row with the palette that is given", () => {
    const row = new Uint32Array(1);
    colorRow(Float64Array.of(-20), row, -120, -20, palettes.gray);
    expect(row[0]).toBe(palettes.gray[255]);
  });
});
