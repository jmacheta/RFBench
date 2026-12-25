/**
 * The waterfall: the pure parts of the spectrogram under a plot — the colour map, the row resampling, the window key
 * that clears the history, the palettes, the display settings of a waterfall tile and the cursor's readout. No Svelte.
 */

import { levelText, readoutText } from "./format";

/**
 * The y axis width of the trace view (tick labels and the unit label) and the space right of its plot area, in CSS pixels; the waterfall view uses the
 * same two margins, so a waterfall tile above or below a trace tile of equal width lines up with its plot area.
 */
export const plot_axis_size = 50;
export const plot_label_size = 30;
export const plot_padding_right = 24;

/** The default number of rows (canvas pixels) a waterfall keeps. */
export const waterfall_rows = 300;

/** The number of entries of the colour map. */
export const palette_size = 256;

/**
 * The colour map: a turbo-like perceptual map as 256 packed pixels (alpha 255, then blue, green, red from the top byte,
 * so a little-endian `Uint32Array` over `ImageData` reads them as RGBA).
 */
export const palette: Uint32Array = (() => {
  const colors = new Uint32Array(palette_size);
  for (let index = 0; index < palette_size; ++index) {
    const x = index / (palette_size - 1);
    // Mikhailov's polynomial fit of the turbo map.
    const red = 0.13572138 + x * (4.6153926 + x * (-42.66032258 + x * (132.13108234 + x * (-152.94239396 + x * 59.28637943))));
    const green = 0.09140261 + x * (2.19418839 + x * (4.84296658 + x * (-14.18503333 + x * (4.27729857 + x * 2.82956604))));
    const blue = 0.1066733 + x * (12.64194608 + x * (-60.58204836 + x * (110.36276771 + x * (-89.90310912 + x * 27.34824973))));
    const byte = (value: number): number => Math.max(0, Math.min(255, Math.round(value * 255)));
    colors[index] = (0xff000000 | (byte(blue) << 16) | (byte(green) << 8) | byte(red)) >>> 0;
  }
  return colors;
})();

/**
 * A palette from a function of x in 0 … 1 to red, green and blue in 0 … 1.
 *
 * @param rgb the colour function
 *
 * @return the 256 packed pixels
 */
function makePalette(rgb: (x: number) => [number, number, number]): Uint32Array {
  const colors = new Uint32Array(palette_size);
  for (let index = 0; index < palette_size; ++index) {
    const [red, green, blue] = rgb(index / (palette_size - 1)).map((value) => Math.max(0, Math.min(255, Math.round(value * 255))));
    colors[index] = (0xff000000 | (blue << 16) | (green << 8) | red) >>> 0;
  }
  return colors;
}

/** The palettes a waterfall tile offers, by id; the first is the default. */
export const palettes: Record<string, Uint32Array> = {
  turbo: palette,
  gray: makePalette((x) => [x, x, x]),
  heat: makePalette((x) => [Math.min(1, 3 * x), Math.min(1, Math.max(0, 3 * x - 1)), Math.min(1, Math.max(0, 3 * x - 2))]),
};

/** The labels of the palettes. */
export const palette_labels: Record<string, string> = { turbo: "Turbo", gray: "Gray", heat: "Heat" };

/**
 * The colour bar of a palette as a CSS gradient over 16 entries.
 *
 * @param name the palette id; an unknown id gives the default
 *
 * @return the CSS background value
 */
export function paletteCss(name: string): string {
  const colors = palettes[name] ?? palette;
  return `linear-gradient(to right, ${Array.from({ length: 16 }, (_, step) => {
    const color = colors[Math.round((step * (palette_size - 1)) / 15)];
    return `rgb(${color & 255} ${(color >> 8) & 255} ${(color >> 16) & 255})`;
  }).join(", ")})`;
}

/** The display settings of one waterfall tile (kept in the tile's `settings`). */
export interface WaterfallSettings {
  follow: boolean; // colour scale from the level axis; floor and ceiling apply when false
  floor: number;
  ceiling: number;
  palette: string;
  rows: number;
}

/** The smallest and largest row count a waterfall keeps. */
export const rows_limits = { min: 20, max: 2000 };

/**
 * Reads a tile's settings with defaults for what is missing or wrong: follow the level axis, floor -120, ceiling -20,
 * the turbo palette, 300 rows (the row count clamped to `rows_limits`; a ceiling not above the floor is lifted).
 *
 * @param raw the tile's `settings`
 *
 * @return the complete settings
 */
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

/**
 * The palette index of a level on the axis `min … max`: levels below the axis take the first colour, levels above it the
 * last one, and a value that is not a number or an empty axis the first.
 *
 * @param value the level
 * @param min the axis bottom
 * @param max the axis top
 *
 * @return the index into `palette`
 */
export function colorIndex(value: number, min: number, max: number): number {
  const scaled = ((value - min) / (max - min)) * (palette_size - 1);
  if (!(scaled > 0)) {
    return 0; // below the axis, NaN, or an empty axis
  }
  return scaled >= palette_size - 1 ? palette_size - 1 : Math.round(scaled);
}

/**
 * Resamples a trace to `out.length` pixels: a pixel takes the maximum of the bins that fall into it, so a narrow signal
 * stays visible; with fewer bins than pixels a bin covers several pixels. NaN bins are skipped; a pixel with no number
 * is -Infinity.
 *
 * @param values the trace values
 * @param out the pixel levels, written in place
 */
export function resampleMax(values: ArrayLike<number>, out: Float64Array): void {
  const count = values.length;
  const width = out.length;
  for (let pixel = 0; pixel < width; ++pixel) {
    const first = Math.floor((pixel * count) / width);
    const last = Math.max(first + 1, Math.floor(((pixel + 1) * count) / width));
    let max = -Infinity;
    for (let bin = first; bin < last && bin < count; ++bin) {
      const value = values[bin];
      if (value > max) {
        max = value;
      }
    }
    out[pixel] = max;
  }
}

/**
 * Colours resampled levels into one row of packed pixels.
 *
 * @param levels the pixel levels from `resampleMax`
 * @param row the packed pixels, written in place; as long as `levels`
 * @param min the axis bottom
 * @param max the axis top
 * @param colors the palette; turbo by default
 */
export function colorRow(levels: ArrayLike<number>, row: Uint32Array, min: number, max: number, colors: Uint32Array = palette): void {
  for (let pixel = 0; pixel < levels.length; ++pixel) {
    row[pixel] = colors[colorIndex(levels[pixel], min, max)];
  }
}

/**
 * The key of an x window: rows drawn under one key align with each other, so the waterfall clears when the key changes.
 *
 * @param xUnit the scaled unit of the x axis
 * @param x the x values
 *
 * @return the key: unit, first value, last value and count
 */
export function windowKey(xUnit: string, x: ArrayLike<number>): string {
  return `${xUnit}:${x[0]}:${x[x.length - 1]}:${x.length}`;
}

/** The smallest height of one waterfall of a stack, in CSS pixels; a stack too short for all of them scrolls. */
export const waterfall_min_height = 120;

/** One drawn row of a waterfall: the frame's time, the channel's unit and its resampled levels, for the cursor's readout. */
export interface WaterfallRow {
  time: string; // the frame's `time`, an ISO date
  unit: string; // the channel's level unit the row was drawn with
  levels: Float32Array; // the row's resampled levels, one per canvas column
}

/**
 * Adds a drawn row to the front of the ring of rows and trims it to the canvas's height: the ring holds the rows the
 * cursor's readout can name, newest first.
 *
 * @param ring the ring of drawn rows, written in place
 * @param row the row just drawn
 * @param limit the canvas's height, the most rows the ring keeps
 */
export function pushRow(ring: WaterfallRow[], row: WaterfallRow, limit: number): void {
  ring.unshift(row);
  if (ring.length > limit) {
    ring.length = limit;
  }
}

/**
 * The canvas cell under a pointer position: the column and the row of the canvas's pixels the pointer stands on. Null
 * when the canvas has no size or no drawn row is under the pointer.
 *
 * @param px the pointer's x in CSS pixels from the canvas's left edge
 * @param py the pointer's y in CSS pixels from the canvas's top edge
 * @param cssWidth the canvas's width in CSS pixels
 * @param cssHeight the canvas's height in CSS pixels
 * @param width the canvas's width in pixels
 * @param height the canvas's height in pixels
 * @param drawn the number of rows drawn into the canvas, newest first
 *
 * @return the cell, or null when no drawn row is under the pointer
 */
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

/**
 * The frequency the cursor's readout names for a canvas column: the x of the bin the column's maximum came from — the
 * bin with the highest value in the column's bin range, taken with the same bin math `resampleMax` uses. A tie takes
 * the first bin; a column without a number takes the first bin of its range.
 *
 * @param col the canvas column
 * @param width the canvas's width in pixels
 * @param count the number of bins of the frame's channel
 * @param x the frame's x values
 * @param values the frame's channel values, one per bin
 *
 * @return the frequency
 */
export function cursorFrequency(col: number, width: number, count: number, x: ArrayLike<number>, values: ArrayLike<number>): number {
  if (count <= 0 || width <= 0) {
    return Number.NaN;
  }
  const first = Math.min(count - 1, Math.max(0, Math.floor((col * count) / width)));
  const last = Math.min(count, Math.max(first + 1, Math.floor(((col + 1) * count) / width)));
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

/**
 * A row's frame time as `12:03:44`, or "" when the text is no valid date.
 *
 * @param time the frame's `time`, an ISO date
 *
 * @return the clock text
 */
export function rowClock(time: string): string {
  const date = new Date(time);
  return Number.isNaN(date.getTime()) ? "" : date.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

/**
 * The cursor readout's text: the channel, the frequency with its unit, the row's time and the level with its unit, in
 * ` · ` parts; a row without a valid time leaves its part out.
 *
 * @param channel the channel's id
 * @param freq the frequency at the cursor
 * @param xUnit the x window's unit
 * @param step the distance of two points
 * @param time the row's frame time
 * @param level the level at the cursor
 * @param unit the channel's level unit
 *
 * @return the text
 */
export function cursorText(channel: string, freq: number, xUnit: string, step: number, time: string, level: number, unit: string): string {
  const parts = [channel, readoutText(freq, xUnit, step)];
  const clock = rowClock(time);
  if (clock !== "") {
    parts.push(clock);
  }
  parts.push(levelText(level, unit));
  return parts.join(" · ");
}
