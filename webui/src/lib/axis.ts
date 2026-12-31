import { pixelRatio } from "./picture_mode";
import type { JsonValue } from "./panel";

export interface Range {
  min: number;
  max: number;
}

/** A range set in another unit does not apply. */
export function axisSetting(settings: Record<string, JsonValue>, id: string, unit: string): Range | "auto" | null {
  const entry = (settings.ranges as Record<string, JsonValue> | undefined)?.[id];
  if (entry === "auto") {
    return "auto";
  }
  if (typeof entry !== "object" || entry === null || Array.isArray(entry)) {
    return null;
  }
  const { min, max } = entry;
  return typeof min === "number" && typeof max === "number" && min < max && entry.unit === unit ? { min, max } : null;
}

export function withAxis(settings: Record<string, JsonValue>, id: string, value: Range | "auto" | null, unit = ""): Record<string, JsonValue> {
  const ranges = { ...((settings.ranges as Record<string, JsonValue> | undefined) ?? {}) };
  if (value === null) {
    delete ranges[id];
  } else {
    ranges[id] = value === "auto" ? value : { min: value.min, max: value.max, unit };
  }
  return ranges;
}

// ponytail: never pruned; one small entry per tile and axis of a page's life
const held = new Map<string, { shown: string; range: Range; complete: boolean }>();

/** Held from the first complete sweep; until one arrives, the fit of the first partial one stands in. */
export function holdRange(key: string, shown: string, complete: boolean, fit: () => Range | null): Range | null {
  const entry = held.get(key);
  if (entry !== undefined && entry.shown === shown && (entry.complete || !complete)) {
    return entry.range;
  }
  const range = fit();
  if (range !== null) {
    held.set(key, { shown, range, complete });
  }
  return range;
}

/** The next sweep fits them again. */
export function forgetRanges(tileId: string): void {
  for (const key of [...held.keys()].filter((key) => key.startsWith(`${tileId}:`))) {
    held.delete(key);
  }
}

/** Whole 10 dB steps, at least 5 dB above the highest value and at least `span` high. */
export function levelRange(min: number, max: number, span: number): Range {
  const top = Math.ceil((max + 5) / 10) * 10;
  return { min: Math.min(Math.floor(min / 10) * 10, top - span) || 0, max: top || 0 };
}

/** 1-2-5 */
function niceStep(value: number): number {
  const power = 10 ** Math.floor(Math.log10(value));
  return (value <= power ? 1 : value <= 2 * power ? 2 : value <= 5 * power ? 5 : 10) * power;
}

/** Whole 1-2-5 steps, about five of them. */
export function niceRange(range: Range): Range {
  const step = niceStep((range.max - range.min || Math.abs(range.max) || 1) / 5);
  const min = Math.floor(range.min / step) * step;
  const max = Math.ceil(range.max / step) * step;
  return { min: min || 0, max: max > min ? max || 0 : min + step };
}

/** `at` is the fixed place in the height: 0 bottom, 1 top. */
export function zoomRange(range: Range, factor: number, at: number): Range {
  const anchor = range.min + at * (range.max - range.min);
  return { min: anchor + (range.min - anchor) * factor, max: anchor + (range.max - anchor) * factor };
}

export function shiftRange(range: Range, share: number): Range {
  const by = share * (range.max - range.min);
  return { min: range.min + by, max: range.max + by };
}

export function outside(values: ArrayLike<number | null | undefined>, range: Range, from = 0, to = values.length - 1): { above: boolean; below: boolean } {
  let above = false;
  let below = false;
  for (let index = from; index <= to; ++index) {
    const value = values[index];
    if (typeof value === "number" && Number.isFinite(value)) {
      above ||= value > range.max;
      below ||= value < range.min;
    }
  }
  return { above, below };
}

interface ClipPlot {
  ctx: CanvasRenderingContext2D;
  data: ArrayLike<ArrayLike<number | null | undefined>>;
  series: { scale?: string; stroke?: unknown }[];
  scales: Record<string, { min?: number; max?: number }>;
  bbox: { left: number; top: number; width: number; height: number };
}

/** Left edge for `y`, right for `y2`; returns `above`, `below` or both, space separated. */
export function drawClipSigns(u: ClipPlot, color: string): string {
  const ratio = pixelRatio();
  const size = 6 * ratio;
  const sides = new Set<string>();
  const { ctx, bbox } = u;
  ctx.save();
  ctx.fillStyle = color;
  // only the points of the zoomed window; x ascends
  const xs = (u.data[0] ?? []) as ArrayLike<number>;
  const window = u.scales.x ?? {};
  let from = 0;
  let to = xs.length - 1;
  while (from <= to && xs[from] < (window.min ?? -Infinity)) {
    ++from;
  }
  while (to >= from && xs[to] > (window.max ?? Infinity)) {
    --to;
  }
  for (const scale of ["y", "y2"]) {
    const { min, max } = u.scales[scale] ?? {};
    if (min === undefined || max === undefined) {
      continue;
    }
    let above = false;
    let below = false;
    u.series.forEach((series, index) => {
      if (index > 0 && (series.scale ?? "y") === scale) {
        const hit = outside(u.data[index] ?? [], { min, max }, from, to);
        above ||= hit.above;
        below ||= hit.below;
      }
    });
    const x = scale === "y" ? bbox.left + size : bbox.left + bbox.width - size;
    const triangle = (tip: number, base: number): void => {
      ctx.beginPath();
      ctx.moveTo(x, tip);
      ctx.lineTo(x + size * 0.8, base);
      ctx.lineTo(x - size * 0.8, base);
      ctx.closePath();
      ctx.fill();
    };
    if (above) {
      sides.add("above");
      triangle(bbox.top, bbox.top + size);
    }
    if (below) {
      sides.add("below");
      triangle(bbox.top + bbox.height, bbox.top + bbox.height - size);
    }
  }
  ctx.restore();
  return [...sides].sort().join(" ");
}
