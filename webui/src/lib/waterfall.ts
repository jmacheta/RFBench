/**
 * The waterfall of doc/webui.md#screens: the pure parts of the spectrogram under a plot — the colour map, the row
 * resampling, the window key that clears the history and the per-device switch kept in localStorage. No Svelte.
 */

/** The number of rows (canvas pixels) the waterfall keeps. */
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

/** The colour bar as a CSS gradient over 16 palette entries. */
export const palette_css = `linear-gradient(to right, ${Array.from({ length: 16 }, (_, step) => {
  const color = palette[Math.round((step * (palette_size - 1)) / 15)];
  return `rgb(${color & 255} ${(color >> 8) & 255} ${(color >> 16) & 255})`;
}).join(", ")})`;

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
 */
export function colorRow(levels: Float64Array, row: Uint32Array, min: number, max: number): void {
  for (let pixel = 0; pixel < levels.length; ++pixel) {
    row[pixel] = palette[colorIndex(levels[pixel], min, max)];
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

/** The localStorage key of one plot's switch. */
function switchKey(deviceId: string, streamId: string): string {
  return `rfb:waterfall:${deviceId}:${streamId}`;
}

/**
 * Whether the waterfall of a plot is switched on; off when nothing was stored.
 *
 * @param deviceId the device id
 * @param streamId the stream id of the plot
 *
 * @return the stored switch
 */
export function storedWaterfall(deviceId: string, streamId: string): boolean {
  return window.localStorage.getItem(switchKey(deviceId, streamId)) === "on";
}

/**
 * Stores the switch of a plot's waterfall.
 *
 * @param deviceId the device id
 * @param streamId the stream id of the plot
 * @param on the switch
 */
export function storeWaterfall(deviceId: string, streamId: string, on: boolean): void {
  window.localStorage.setItem(switchKey(deviceId, streamId), on ? "on" : "off");
}
