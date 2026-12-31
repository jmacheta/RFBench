import type uPlot from "uplot";
import type { Range } from "./axis";
import { niceRange } from "./axis";
import type { SchemaJson, SchemaStream } from "./panel";
import { isSParameterStream } from "./vna";
import type { ColorBar } from "./picture";
import { colorRow, palette_size } from "./waterfall";

/** Painted under the traces, with the level axis it calls for. */
export interface Underlay {
  axis: Range | null;
  draw: (u: uPlot, xUnit: string) => void;
  bar: ColorBar;
}

export function isImage(stream: SchemaStream): boolean {
  return (stream.y_unit ?? "") !== "";
}

/** A one-dimensional spectrum of the same group, else the first one. */
export function traceStreamFor(schema: SchemaJson, image: SchemaStream): SchemaStream | undefined {
  const traces = (schema.streams ?? []).filter(
    (stream) => (stream.kind ?? "trace") === "trace" && !isImage(stream) && (stream.channels?.length ?? 1) > 0 && !isSParameterStream(schema, stream),
  );
  return traces.find((stream) => stream.group === image.group) ?? traces[0];
}

/** What a trace's levels get and an image's do not: the offset to add, and whether transducers are on. */
export function traceCorrections(
  schema: SchemaJson,
  image: SchemaStream,
  of: (stream: string) => { level_offset?: number; transducers?: { enabled?: boolean }[] },
): { offset: number; transducers: boolean } {
  const trace = traceStreamFor(schema, image);
  const settings = trace === undefined ? {} : of(trace.id);
  return { offset: settings.level_offset ?? 0, transducers: (settings.transducers ?? []).some((factor) => factor.enabled !== false) };
}

/** Never below the scale before it, so the colours do not move from frame to frame. */
export function hitRange(hits: ArrayLike<number>, held: Range | null): Range {
  let max = 0;
  for (let index = 0; index < hits.length; ++index) {
    if (hits[index] > max) {
      max = hits[index];
    }
  }
  return held !== null && max <= held.max ? held : { min: 0, max: niceRange({ min: 0, max: max || 1 }).max };
}

/** Logarithmic, so that a rare signal stays visible beside a steady carrier; a cell without a hit is transparent. */
export function colorHits(hits: ArrayLike<number>, pixels: Uint32Array, range: Range, colors: Uint32Array): void {
  const span = Math.log1p(range.max - range.min);
  for (let index = 0; index < hits.length; ++index) {
    const over = hits[index] - range.min;
    pixels[index] = over > 0 ? colors[Math.min(palette_size - 1, Math.round((Math.log1p(over) / span) * (palette_size - 1)))] : 0;
  }
}

/** `pixels` is written in place and as long as `levels`. */
export function colorLevels(levels: Float32Array, columns: number, pixels: Uint32Array, range: Range, colors: Uint32Array): void {
  for (let start = 0; start + columns <= levels.length; start += columns) {
    colorRow(levels.subarray(start, start + columns), pixels.subarray(start, start + columns), range.min, range.max, colors);
  }
}
