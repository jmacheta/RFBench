import { levelText, readoutText } from "./format";

/** CSS pixels; shared with the trace view, so a waterfall tile above or below one lines up with its plot area. */
export const plot_axis_size = 50;
export const plot_label_size = 30;
export const plot_padding_right = 24;

export const waterfall_rows = 300;

export const palette_size = 256;

/** Turbo as packed pixels: alpha 255, then blue, green, red from the top byte, so a little-endian Uint32Array reads as RGBA. */
export const palette: Uint32Array = (() => {
  const colors = new Uint32Array(palette_size);
  for (let index = 0; index < palette_size; ++index) {
    const x = index / (palette_size - 1);
    // Turbo, Copyright 2019 Google LLC, Apache-2.0: Anton Mikhailov, polynomial by Ruofei Du
    const red = 0.13572138 + x * (4.6153926 + x * (-42.66032258 + x * (132.13108234 + x * (-152.94239396 + x * 59.28637943))));
    const green = 0.09140261 + x * (2.19418839 + x * (4.84296658 + x * (-14.18503333 + x * (4.27729857 + x * 2.82956604))));
    const blue = 0.1066733 + x * (12.64194608 + x * (-60.58204836 + x * (110.36276771 + x * (-89.90310912 + x * 27.34824973))));
    const byte = (value: number): number => Math.max(0, Math.min(255, Math.round(value * 255)));
    colors[index] = (0xff000000 | (byte(blue) << 16) | (byte(green) << 8) | byte(red)) >>> 0;
  }
  return colors;
})();

/** `rgb` takes 0 … 1 and gives 0 … 1. */
function makePalette(rgb: (x: number) => [number, number, number]): Uint32Array {
  const colors = new Uint32Array(palette_size);
  for (let index = 0; index < palette_size; ++index) {
    const [red, green, blue] = rgb(index / (palette_size - 1)).map((value) => Math.max(0, Math.min(255, Math.round(value * 255))));
    colors[index] = (0xff000000 | (blue << 16) | (green << 8) | red) >>> 0;
  }
  return colors;
}

/** The first is the default. */
export const palettes: Record<string, Uint32Array> = {
  turbo: palette,
  gray: makePalette((x) => [x, x, x]),
  heat: makePalette((x) => [Math.min(1, 3 * x), Math.min(1, Math.max(0, 3 * x - 1)), Math.min(1, Math.max(0, 3 * x - 2))]),
};

export const palette_labels: Record<string, string> = { turbo: "Turbo", gray: "Gray", heat: "Heat" };

/** An unknown id gives the default. */
export function paletteCss(name: string): string {
  const colors = palettes[name] ?? palette;
  return `linear-gradient(to right, ${Array.from({ length: 16 }, (_, step) => {
    const color = colors[Math.round((step * (palette_size - 1)) / 15)];
    return `rgb(${color & 255} ${(color >> 8) & 255} ${(color >> 16) & 255})`;
  }).join(", ")})`;
}

export interface WaterfallSettings {
  follow: boolean; // colour scale from the level axis; floor and ceiling apply when false
  floor: number;
  ceiling: number;
  palette: string;
  rows: number;
}

export const rows_limits = { min: 20, max: 2000 };

/** A ceiling not above the floor is lifted. */
export function waterfallSettings(raw: Record<string, unknown>): WaterfallSettings {
  const number = (value: unknown, fallback: number): number => (typeof value === "number" && Number.isFinite(value) ? value : fallback);
  const floor = number(raw.floor, -120);
  const ceiling = number(raw.ceiling, -20);
  return {
    follow: raw.follow !== false,
    floor,
    ceiling: ceiling > floor ? ceiling : floor + 1,
    palette: typeof raw.palette === "string" && raw.palette in palettes ? raw.palette : "turbo",
    rows: Math.round(Math.max(rows_limits.min, Math.min(rows_limits.max, number(raw.rows, waterfall_rows)))),
  };
}

export function colorIndex(value: number, min: number, max: number): number {
  const scaled = ((value - min) / (max - min)) * (palette_size - 1);
  if (!(scaled > 0)) {
    return 0; // below the axis, NaN, or an empty axis
  }
  return scaled >= palette_size - 1 ? palette_size - 1 : Math.round(scaled);
}

/** The bins of a column, the last one past the end. `uneven` holds the x of every bin where their spacing differs. */
function binsOf(col: number, width: number, count: number, uneven?: ArrayLike<number>): [number, number] {
  const edge = (at: number): number => {
    if (uneven === undefined) {
      return Math.floor((at * count) / width);
    }
    const x = uneven[0] + (at / width) * (uneven[count - 1] - uneven[0]);
    let low = 0;
    let high = count;
    while (low < high) {
      const middle = (low + high) >> 1;
      if (uneven[middle] < x) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    return low;
  };
  const first = Math.min(count - 1, Math.max(0, edge(col)));
  return [first, Math.min(count, Math.max(first + 1, col + 1 === width ? count : edge(col + 1)))];
}

/** A pixel takes the maximum of its bins, so a narrow signal stays visible; one with no number is -Infinity. */
export function resampleMax(values: ArrayLike<number>, out: Float64Array, uneven?: ArrayLike<number>): void {
  const count = values.length;
  const width = out.length;
  for (let pixel = 0; pixel < width; ++pixel) {
    const [first, last] = binsOf(pixel, width, count, uneven);
    let max = -Infinity;
    for (let bin = first; bin < last; ++bin) {
      const value = values[bin];
      if (value > max) {
        max = value;
      }
    }
    out[pixel] = max;
  }
}

/** `row` is written in place and as long as `levels`. */
export function colorRow(levels: ArrayLike<number>, row: Uint32Array, min: number, max: number, colors: Uint32Array = palette): void {
  for (let pixel = 0; pixel < levels.length; ++pixel) {
    row[pixel] = colors[colorIndex(levels[pixel], min, max)];
  }
}

/** Rows drawn under one key align with each other; the waterfall clears when it changes. */
export function windowKey(xUnit: string, x: ArrayLike<number>): string {
  return `${xUnit}:${x[0]}:${x[x.length - 1]}:${x.length}`;
}

/** CSS pixels; a stack too short for all of them scrolls. */
export const waterfall_min_height = 120;

export interface WaterfallRow {
  time: string; // the frame's `time`, an ISO date
  unit: string; // the channel's level unit the row was drawn with
  levels: Float32Array; // the row's resampled levels, one per canvas column
}

/** Newest first; `limit` is the canvas's height. */
export function pushRow(ring: WaterfallRow[], row: WaterfallRow, limit: number): void {
  ring.unshift(row);
  if (ring.length > limit) {
    ring.length = limit;
  }
}

/** Pointer and sizes in CSS pixels from the canvas's top left; null when no drawn row is under it. */
export function cursorCell(
  px: number,
  py: number,
  cssWidth: number,
  cssHeight: number,
  width: number,
  height: number,
  drawn: number,
): { col: number; row: number } | null {
  if (cssWidth <= 0 || cssHeight <= 0 || width <= 0 || height <= 0 || drawn <= 0) {
    return null;
  }
  const row = Math.floor((py / cssHeight) * height);
  if (row < 0 || row >= drawn) {
    return null;
  }
  const col = Math.min(width - 1, Math.max(0, Math.floor((px / cssWidth) * width)));
  return { col, row };
}

/** The x of the bin the column's maximum came from, by the bin math of `resampleMax`. */
export function cursorFrequency(col: number, width: number, count: number, x: ArrayLike<number>, values: ArrayLike<number>, uneven = false): number {
  if (count <= 0 || width <= 0) {
    return Number.NaN;
  }
  const [first, last] = binsOf(col, width, count, uneven ? x : undefined);
  let best = first;
  let max = -Infinity;
  for (let bin = first; bin < last; ++bin) {
    const value = values[bin];
    if (value > max) {
      max = value;
      best = bin;
    }
  }
  return x[best];
}

/** `12:03:44`, or "" when the text is no valid date */
export function rowClock(time: string): string {
  const date = new Date(time);
  return Number.isNaN(date.getTime()) ? "" : date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

/** A row without a valid time leaves its part out. */
export function cursorText(channel: string, freq: number, xUnit: string, step: number, time: string, level: number, unit: string): string {
  const parts = [channel, readoutText(freq, xUnit, step)];
  const clock = rowClock(time);
  if (clock !== "") {
    parts.push(clock);
  }
  parts.push(levelText(level, unit));
  return parts.join(" · ");
}
