import { clockText } from "./format";
import { describe, expect, it } from "vitest";
import {
  colorIndex,
  colorRow,
  cursorCell,
  cursorFrequency,
  cursorText,
  palette,
  palette_size,
  paletteCss,
  palettes,
  pushRow,
  resampleMax,
  rows_limits,
  waterfallSettings,
  windowKey,
  type WaterfallRow,
} from "./waterfall";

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
  it("puts bins of uneven spacing where their x is, and the cursor reads them there", () => {
    const x = [0, 1, 2, 3, 4, 100];
    const out = new Float64Array(10);
    resampleMax([1, 2, 3, 4, 5, 6], out, x);
    expect(Array.from(out)).toEqual([5, 6, 6, 6, 6, 6, 6, 6, 6, 6]);
    expect(cursorFrequency(0, 10, 6, x, [1, 9, 3, 4, 5, 6], true)).toBe(1);
    expect(cursorFrequency(9, 10, 6, x, [1, 9, 3, 4, 5, 6], true)).toBe(100);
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

describe("pushRow", () => {
  const row = (time: string): WaterfallRow => ({ time, unit: "dBm", levels: Float32Array.from([-120]) });
  it("keeps the newest row first and trims the ring to the limit", () => {
    const ring: WaterfallRow[] = [];
    pushRow(ring, row("a"), 3);
    pushRow(ring, row("b"), 3);
    expect(ring.map((entry) => entry.time)).toEqual(["b", "a"]);
    pushRow(ring, row("c"), 3);
    pushRow(ring, row("d"), 3);
    expect(ring.map((entry) => entry.time)).toEqual(["d", "c", "b"]);
  });
});

describe("cursorCell", () => {
  it("maps a pointer position onto the canvas cell of a drawn row", () => {
    // A 200×100 CSS canvas of 400×200 pixels.
    expect(cursorCell(100, 50, 200, 100, 400, 200, 200)).toEqual({ col: 200, row: 100 });
  });
  it("is null where no drawn row is", () => {
    expect(cursorCell(100, 90, 200, 100, 400, 200, 50)).toBeNull(); // row 180 of 50 drawn rows
    expect(cursorCell(100, 25, 200, 100, 400, 200, 50)).toBeNull(); // row 50: the first row without data
    expect(cursorCell(100, 50, 200, 100, 400, 200, 0)).toBeNull();
  });
  it("is null for a canvas without a size", () => {
    expect(cursorCell(10, 10, 200, 0, 400, 200, 10)).toBeNull();
    expect(cursorCell(10, 10, 200, 100, 400, 0, 10)).toBeNull();
    expect(cursorCell(10, 10, 0, 100, 400, 200, 10)).toBeNull();
    expect(cursorCell(10, 10, 200, 100, 0, 200, 10)).toBeNull();
  });
  it("clamps the column inside the canvas", () => {
    expect(cursorCell(200, 10, 200, 100, 400, 200, 200)?.col).toBe(399);
    expect(cursorCell(-5, 10, 200, 100, 400, 200, 200)?.col).toBe(0);
  });
});

describe("cursorFrequency", () => {
  it("is no number without bins or without columns", () => {
    expect(cursorFrequency(0, 10, 0, [], [])).toBeNaN();
    expect(cursorFrequency(0, 0, 4, [1, 2, 3, 4], [1, 2, 3, 4])).toBeNaN();
  });
  it("names the x of the bin the column's maximum came from", () => {
    // 4 bins over 2 columns: column 0 covers bins 0..1, column 1 covers bins 2..3.
    const x = [88, 98, 108, 118];
    const values = [-100, -50, -60, -70];
    expect(cursorFrequency(0, 2, 4, x, values)).toBe(98);
    expect(cursorFrequency(1, 2, 4, x, values)).toBe(108);
  });
  it("maps several columns onto one bin when the trace is shorter than the canvas", () => {
    // 2 bins over 6 columns: columns 0..2 cover bin 0, columns 3..5 cover bin 1.
    const x = [10, 20];
    const values = [-30, -40];
    expect(cursorFrequency(0, 6, 2, x, values)).toBe(10);
    expect(cursorFrequency(2, 6, 2, x, values)).toBe(10);
    expect(cursorFrequency(3, 6, 2, x, values)).toBe(20);
    expect(cursorFrequency(5, 6, 2, x, values)).toBe(20);
  });
  it("takes the first bin on a tie and keeps a column without numbers in its range", () => {
    expect(cursorFrequency(0, 1, 2, [7, 8], [-5, -5])).toBe(7);
    expect(cursorFrequency(0, 1, 2, [7, 8], [Number.NaN, Number.NaN])).toBe(7);
  });
});

describe("clockText", () => {
  it("shows a valid date as its clock time", () => {
    expect(clockText("2026-12-13T10:20:30.500Z")).toMatch(/^\d\d:\d\d:\d\d$/);
  });
  it("shows nothing for a text that is no date", () => {
    expect(clockText("")).toBe("");
    expect(clockText("not a date")).toBe("");
  });
});

describe("cursorText", () => {
  it("names the channel, the frequency, the time and the level", () => {
    const text = cursorText("trace[2]", 98.5, "MHz", 0.1, "2026-12-13T10:20:30.500Z", -72.25, "dBm");
    expect(text).toMatch(/^trace\[2\] · 98.5 MHz · \d\d:\d\d:\d\d · −72\.[23] dBm$/);
  });
  it("leaves the time out when the row carries no valid one", () => {
    expect(cursorText("trace[1]", 100, "MHz", 0.1, "", -30, "dBm")).toBe("trace[1] · 100.0 MHz · −30.0 dBm");
  });
});


describe("the legend of a palette", () => {
  it("runs through sixteen stops from its first colour to its last, and falls back to turbo", () => {
    const stops = paletteCss("turbo").match(/rgb\([^)]*\)/g)!;
    const rgb = (color: number) => `rgb(${color & 255} ${(color >> 8) & 255} ${(color >> 16) & 255})`;
    expect(stops).toHaveLength(16);
    expect([stops[0], stops[15]]).toEqual([rgb(palettes.turbo[0]), rgb(palettes.turbo[255])]);
    expect(paletteCss("no such palette")).toBe(paletteCss("turbo"));
    expect(paletteCss("turbo").startsWith("linear-gradient(to right, rgb(")).toBe(true);
  });
});
