/**
 * The two-dimensional streams (a persistence bitmap, a spectrogram): the pure parts of their views — which stream is an
 * image, the trace stream drawn over a persistence bitmap, the colouring of the cells and the colour scale. No Svelte.
 */

import type uPlot from "uplot";
import type { Range } from "./axis";
import { niceRange } from "./axis";
import type { SchemaJson, SchemaStream } from "./panel";
import { isSParameterStream } from "./vna";
import type { ColorBar } from "./picture";
import { colorRow, palette_size } from "./waterfall";

/** What a view paints under the traces of a trace plot, and the level axis the painting calls for. */
export interface Underlay {
  axis: Range | null;
  draw: (u: uPlot, xUnit: string) => void;
  bar: ColorBar; // its colour scale
}

/** Whether a stream delivers two-dimensional frames. */
export function isImage(stream: SchemaStream): boolean {
  return (stream.y_unit ?? "") !== "";
}

/**
 * The trace stream whose traces are drawn over an image stream: a one-dimensional spectrum of the same group, else the
 * first one; undefined when the device has none.
 */
export function traceStreamFor(schema: SchemaJson, image: SchemaStream): SchemaStream | undefined {
  const traces = (schema.streams ?? []).filter(
    (stream) => (stream.kind ?? "trace") === "trace" && !isImage(stream) && (stream.channels?.length ?? 1) > 0 && !isSParameterStream(schema, stream),
  );
  return traces.find((stream) => stream.group === image.group) ?? traces[0];
}

/**
 * The colour scale a persistence bitmap calls for: from no hit to the next 1-2-5 step above the most hit cell seen, and
 * never below the scale before it, so the colours do not move from frame to frame.
 *
 * @param hits the bitmap
 * @param held the scale before this frame, null for the first one of a window
 *
 * @return the scale
 */
export function hitRange(hits: ArrayLike<number>, held: Range | null): Range {
  let max = 0;
  for (let index = 0; index < hits.length; ++index) {
    if (hits[index] > max) {
      max = hits[index];
    }
  }
  return held !== null && max <= held.max ? held : { min: 0, max: niceRange({ min: 0, max: max || 1 }).max };
}

/**
 * Colours hit counts on a logarithmic scale, so that a rare signal stays visible beside a steady carrier. A cell
 * without a hit, and one at or below the bottom of a raised scale, stays transparent.
 *
 * @param hits the bitmap
 * @param pixels the packed pixels, written in place; as long as `hits`
 * @param range the colour scale in hits
 * @param colors the palette
 */
export function colorHits(hits: ArrayLike<number>, pixels: Uint32Array, range: Range, colors: Uint32Array): void {
  const span = Math.log1p(range.max - range.min);
  for (let index = 0; index < hits.length; ++index) {
    const over = hits[index] - range.min;
    pixels[index] = over > 0 ? colors[Math.min(palette_size - 1, Math.round((Math.log1p(over) / span) * (palette_size - 1)))] : 0;
  }
}

/**
 * Colours a two-dimensional level image, rows as they come.
 *
 * @param levels the levels, rows of `columns`
 * @param columns the cells of a row
 * @param pixels the packed pixels, written in place; as long as `levels`
 * @param range the colour scale
 * @param colors the palette
 */
export function colorLevels(levels: Float32Array, columns: number, pixels: Uint32Array, range: Range, colors: Uint32Array): void {
  for (let start = 0; start + columns <= levels.length; start += columns) {
    colorRow(levels.subarray(start, start + columns), pixels.subarray(start, start + columns), range.min, range.max, colors);
  }
}
