import { pictureScale, pixelRatio } from "./picture_mode";
import type uPlot from "uplot";
import { levelRange, niceRange, type Range } from "./axis";
import { display_digits, formatQuantity, formatValue, isLog, numberText, pointSpacing } from "./format";
import type { Readout } from "./measure";
import type { MeasurementArt } from "./measurement";
import type { Axis, DecodedChannel, DecodedFrame } from "./protocol";
import type { JsonValue, SchemaJson } from "./panel";

/** A canvas reads no custom property. */
export const plot_font = '"RFBench Sans", system-ui, sans-serif';

/** CSS pixels; shared with the trace view, so a waterfall tile above or below one lines up with its plot area. */
export const plot_axis_size = 50;
export const plot_label_size = 30;
export const plot_padding_right = 24;

/** `fallback` while the property is not set */
export function cssColor(name: string, fallback: string): string {
  const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  return value === "" ? fallback : value;
}

export const seriesColor = (series: PlotSeries, index: number): string => (series.pieces !== undefined ? limitColor(null) : cssColor(`--uplot-trace-${series.color ?? (index % 12) + 1}`, "#0057b8"));

/** The server's judgement of a piece of a limit line; null or absent: nothing judged there. */
export type LimitState = "pass" | "close" | "fail" | null;

/** In the plot's x unit. */
export interface LimitPiece {
  from: number;
  to: number;
  state?: LimitState;
}

export const limitColor = (state: LimitState | undefined): string => cssColor(`--limit-${state ?? "none"}`, "#767d89");

/** One stroke for a line whose pieces differ in colour: no joints, so no gaps, and a dash runs through. */
export function limitStroke(u: uPlot, pieces: LimitPiece[]): CanvasGradient | string {
  const { min, max } = u.scales.x;
  const { left, width } = u.bbox;
  const shown = pieces.filter((piece) => piece.to > piece.from && piece.to > (min ?? Infinity) && piece.from < (max ?? -Infinity));
  if (shown.length === 0 || !(width > 0)) {
    return limitColor(null);
  }
  const gradient = u.ctx.createLinearGradient(left, 0, left + width, 0);
  const offset = (x: number): number => Math.min(1, Math.max(0, (u.valToPos(Math.min(max!, Math.max(min!, x)), "x", true) - left) / width));
  for (const piece of shown) {
    const color = limitColor(piece.state);
    gradient.addColorStop(offset(piece.from), color);
    gradient.addColorStop(offset(piece.to), color);
  }
  return gradient;
}

export const seriesName = (series: PlotSeries): string => series.name ?? series.id.replace(/^line:/, "");

const quantity_names: [RegExp, string][] = [
  [/^[kMG]?Hz$/, "Frequency"],
  [/^[mµnp]?s$/, "Time"],
  [/^[mc]?m$/, "Distance"],
  [/^°$/, "Phase"],
  [/^(dB|FS|[mµnp]?[VWA]$)/, "Level"],
];

/** `Frequency (MHz)` */
export function axisTitle(unit: string, name = quantity_names.find(([pattern]) => pattern.test(unit))?.[1] ?? ""): string {
  return name === "" ? unit : unit === "" ? name : `${name} (${unit})`;
}

export function axisStyle(side: "x" | "y", grid: string | null, color: string) {
  const k = pictureScale();
  const font = `${Math.round(12 * k)}px ${plot_font}`;
  return {
    font,
    labelFont: `600 ${font}`,
    space: (side === "x" ? 60 : 44) * k,
    gap: 5 * k,
    size: (side === "x" ? 28 : plot_axis_size) * k,
    labelSize: (side === "x" ? 20 : plot_label_size) * k,
    grid: grid === null ? { show: false } : { stroke: grid, width: k },
    ticks: { stroke: color, size: 5 * k, width: k },
    stroke: color,
  };
}

export interface PlotSeries {
  id: string;
  unit: string;
  values: Float64Array;
  raw?: boolean; // the channel's own float32 data; a complex channel's magnitude is computed
  dash?: number[];
  color?: number; // the trace colour slot, 1–12; unset cycles the colours by position
  name?: string; // what the plot calls the line where that is not its id
  pieces?: LimitPiece[]; // of a limit line, coloured by their state
  failing?: Failing; // where the trace fails a limit line
}

/** In the plot's x unit; the last is the worst margin's. */
export interface Failing {
  ranges: [number, number][];
  worst: number | null;
}

export interface PlotData {
  x: Float64Array;
  xUnit: string;
  series: PlotSeries[];
}

/** x in the plot's x unit */
export interface PlotMarker {
  id: string;
  x: number;
  y: number;
  left?: number;
  right?: number;
  noise?: number;
  noise_unit?: string;
}

/** A cross for a peak, a diamond for its final measurement; `color` is the trace's slot. */
export interface PlotPoint {
  x: number;
  y: number;
  final: boolean;
  color: number;
  shape?: "diamond"; // hollow until final; else a peak is a cross
  fail?: boolean;
}

export interface PlotUnit {
  key: string; // its identity across frames and layouts
  noDots?: boolean; // sparse points are not marked: a run's result
  trace?: number; // the layer-2 trace the split plot draws; unset in the overlay, where a new marker sits on trace 1
  data: PlotData;
  axis: { min: number; max: number } | null; // the fixed level range, null to scale to the data
  markers: PlotMarker[]; // the markers drawn on it, in the plot's x unit
  displayLine?: number; // a level
  art?: MeasurementArt | null; // the measurement's bands, lines and marks on it, in the plot's x unit
  memoryNames: { name: string; x: number; y: number }[]; // the shown memories named at their line's last point
  xs: number[]; // the frame's x values, one per point, in its x unit
  readouts: Readout[]; // the drawn frame's marker readouts
  logX?: "decades" | "window"; // a log x axis in whole decades, or from the first to the last point; its ticks are in SI units
  points?: PlotPoint[]; // of a peak list, in the plot's x unit
  logY?: boolean; // whole decades of the fixed axis; no axis control
  xName?: string; // in place of the quantity and unit under the x axis
  yName?: string; // the quantity of the y axis where the unit does not tell it
}

/** smallest first */
const frequency_scales: { factor: number; unit: string }[] = [
  { factor: 1, unit: "Hz" },
  { factor: 1e3, unit: "kHz" },
  { factor: 1e6, unit: "MHz" },
  { factor: 1e9, unit: "GHz" },
];

/** Empty when the axis holds none. */
export function axisValues(axis: Axis): number[] {
  if (axis.points !== undefined) {
    return axis.points;
  }
  const count = axis.count ?? 0;
  const start = axis.start ?? 0;
  const stop = axis.stop ?? 0;
  if (count <= 0) {
    return [];
  }
  if (count === 1) {
    return [start];
  }
  const step = (stop - start) / (count - 1);
  return Array.from({ length: count }, (_, index) => start + index * step);
}

/** The largest prefix whose values stay below 1000. */
export function scaleFrequency(values: number[], unit: string): { values: number[]; unit: string } {
  if (unit !== "Hz") {
    return { values, unit };
  }
  let largest = frequency_scales[frequency_scales.length - 1];
  let max = 0;
  for (const value of values) {
    max = Math.max(max, Math.abs(value));
  }
  for (const scale of frequency_scales) {
    if (max / scale.factor < 1000) {
      largest = scale;
      break;
    }
  }
  return { values: values.map((value) => value / largest.factor), unit: largest.unit };
}

/** largest unit first */
const time_scales: { factor: number; unit: string }[] = [
  { factor: 1, unit: "s" },
  { factor: 1e-3, unit: "ms" },
  { factor: 1e-6, unit: "µs" },
  { factor: 1e-9, unit: "ns" },
  { factor: 1e-12, unit: "ps" },
];
const length_scales: { factor: number; unit: string }[] = [
  { factor: 1, unit: "m" },
  { factor: 1e-2, unit: "cm" },
  { factor: 1e-3, unit: "mm" },
];

const linear_scales = ["", "m", "µ", "n", "p"].map((prefix, at) => ({ factor: 10 ** (-3 * at), prefix }));

/** The ticks read `20 ns`; uPlot would round 0.00000002 s to `0`. The values stay in the raw unit. */
export function axisScale(values: Float64Array | number[], unit: string): { factor: number; unit: string } {
  const linear = unit === "V" || unit === "W" || unit === "A";
  const table = unit === "s" ? time_scales : unit === "m" ? length_scales : linear ? linear_scales.map(({ factor, prefix }) => ({ factor, unit: prefix + unit })) : null;
  if (table === null) {
    return { factor: 1, unit };
  }
  let max = 0;
  for (const value of values) {
    if (Number.isFinite(value)) {
      max = Math.max(max, Math.abs(value));
    }
  }
  if (linear && max === 0) {
    return { factor: 1, unit };
  }
  let chosen = table[table.length - 1]; // below every prefix's reach, the smallest unit reads best
  for (const scale of table) {
    if (max / scale.factor >= 1) {
      chosen = scale;
      break;
    }
  }
  return chosen;
}

/** re and im back to back, one value a point */
export function magnitudeDb(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const re = values[2 * index];
    const im = values[2 * index + 1];
    out[index] = 10 * Math.log10(re * re + im * im);
  }
  return out;
}

/** A complex channel becomes its magnitude in dB. */
export function channelValues(channel: DecodedChannel): Float64Array {
  return channel.complex ? magnitudeDb(channel.values) : Float64Array.from(channel.values);
}

/** A complex one's magnitude. */
export function levelsOfChannel(channel: DecodedChannel): ArrayLike<number> {
  if (channel.complex) {
    return magnitudeDb(channel.values);
  }
  const factor = channel.unit === "W" ? 10 : channel.unit === "V" ? 20 : 0;
  return factor === 0 ? channel.values : Float64Array.from(channel.values, (value) => factor * Math.log10(value));
}

/** null for a 2-D frame: it has a y axis */
export function frameToPlotData(frame: DecodedFrame): PlotData | null {
  if (frame.header.y !== null) {
    return null;
  }
  const scaled = scaleFrequency(axisValues(frame.header.x), frame.header.x.unit ?? "");
  return {
    x: Float64Array.from(scaled.values),
    xUnit: scaled.unit,
    series: frame.channels.map((channel) => ({ id: channel.id, unit: channel.unit, values: channelValues(channel), raw: !channel.complex })),
  };
}

/** 0 without a frame */
export function frameStep(frame: DecodedFrame | null): number {
  return frame === null ? 0 : pointSpacing(axisValues(frame.header.x));
}

/** No parameter carries them. */
export const computed: Record<string, { label: string; unit?: string }> = {
  "run.title": { label: "Run" },
  "run.state": { label: "State" },
  "run.time": { label: "Run time" },
  "fft.rbw": { label: "RBW", unit: "Hz" },
  "fft.enbw_ratio": { label: "ENBW ratio" },
  "fft.detector": { label: "FFT detector" },
  "fft.window": { label: "Window" },
  "fft.size": { label: "FFT size" },
  "fft.averages": { label: "FFTs" },
};

/** An id the schema does not hold shows as its id without a unit. */
export function plotProvenance(provenance: Record<string, unknown>, schema: SchemaJson): string {
  const parameters = new Map((schema.parameters ?? []).map((parameter) => [parameter.id, parameter]));
  return Object.entries(provenance)
    .map(([id, value]) => {
      const parameter = parameters.get(id) ?? computed[id];
      const label = parameter === undefined || parameter.label === undefined || parameter.label === "" ? id : parameter.label;
      const unit = parameter?.unit ?? "";
      if (typeof value === "number") {
        return `${label} ${formatQuantity(value, unit, display_digits)}`;
      }
      return unit === "" ? `${label} ${formatValue(value)}` : `${label} ${formatValue(value)} ${unit}`;
    })
    .join(", ");
}

export function isStale(frameSettingsSequence: number, lastWriteSequence: number): boolean {
  return frameSettingsSequence < lastWriteSequence;
}

function levelNumber(value: JsonValue | undefined): number | null {
  return typeof value === "number" && Number.isFinite(value) ? value : null;
}

/** Found by tag, never by id. A linear reference level spans from 0, the display range being in dB. */
export function levelAxis(values: Record<string, JsonValue | undefined>, schema: SchemaJson): { min: number; max: number } | null {
  let ref: number | null = null;
  let range: number | null = null;
  let unit = "";
  for (const parameter of schema.parameters ?? []) {
    if (parameter.tag === "spectrum.ref_level") {
      ref = levelNumber(values[parameter.id]);
      unit = parameter.unit ?? "";
    } else if (parameter.tag === "spectrum.display_range") {
      range = levelNumber(values[parameter.id]);
    }
  }
  if (ref !== null && unit !== "" && !isLog(unit)) {
    return ref > 0 ? { min: 0, max: ref } : null;
  }
  if (ref === null || range === null) {
    return null;
  }
  return { min: ref - range, max: ref };
}

/** The levels of an axis `db` higher. */
export function raisedAxis(axis: { min: number; max: number }, db: number, unit: string): { min: number; max: number } {
  if (isLog(unit) || unit === "") {
    return { min: axis.min + db, max: axis.max + db };
  }
  const factor = 10 ** (db / (unit === "W" ? 10 : 20));
  return { min: axis.min * factor, max: axis.max * factor };
}

/** null when no value is finite. */
function extentOf(series: ArrayLike<number>[]): { min: number; max: number } | null {
  let min = Infinity;
  let max = -Infinity;
  for (const values of series) {
    for (let index = 0; index < values.length; ++index) {
      if (Number.isFinite(values[index])) {
        min = Math.min(min, values[index]);
        max = Math.max(max, values[index]);
      }
    }
  }
  return min > max ? null : { min, max };
}

/** Whole `step`s, so the axis is stable from frame to frame; null when no value is finite. */
export function roundedRange(series: ArrayLike<number>[], step: number): { min: number; max: number } | null {
  const extent = extentOf(series);
  if (extent === null) {
    return null;
  }
  const low = Math.floor(extent.min / step) * step;
  const high = Math.ceil(extent.max / step) * step;
  return { min: low || 0, max: high === low ? low + step : high || 0 }; // `|| 0` normalises a −0 edge
}

export const stableLevelAxis = (data: PlotData): { min: number; max: number } | null => roundedRange(data.series.map((series) => series.values), 10);

/** 100 dB for a level, 40 dB for a ratio; any other unit fits its values. */
export function defaultLevelAxis(data: PlotData): Range | null {
  const extent = extentOf(data.series.map((series) => series.values));
  if (extent === null) {
    return null;
  }
  const { min, max } = extent;
  const unit = data.series[0]?.unit ?? "";
  if (!unit.startsWith("dB")) {
    return niceRange({ min, max });
  }
  if (unit === "dB") {
    return levelRange(min, max, 40);
  }
  // A spectrum's first sweep may hold only noise: it stands near the bottom, the room above is for the signals.
  const range = levelRange(min, max, 0);
  return { min: range.min, max: Math.max(range.max, range.min + 100) };
}

/** The point nearest to a failing range when the grid has none inside. */
export function failingPoints(xs: ArrayLike<number>, values: ArrayLike<number>, failing: Failing): { runs: number[][]; worst: number | null } {
  const drawn = Array.from({ length: xs.length }, (_, index) => index).filter((index) => Number.isFinite(values[index]));
  const nearest = (x: number): number | null =>
    drawn.reduce<number | null>((best, index) => (best === null || Math.abs(xs[index] - x) < Math.abs(xs[best] - x) ? index : best), null);
  const runs = failing.ranges.map(([from, to]) => {
    const inside = drawn.filter((index) => xs[index] >= from && xs[index] <= to);
    if (inside.length > 0) {
      return inside;
    }
    const fallback = nearest((from + to) / 2);
    return fallback === null ? inside : [fallback];
  });
  return { runs, worst: failing.worst === null ? null : nearest(failing.worst) };
}

export function drawFailing(ctx: CanvasRenderingContext2D, at: (index: number) => [number, number], points: { runs: number[][]; worst: number | null }, ratio: number): void {
  ctx.save();
  ctx.setLineDash([]);
  ctx.strokeStyle = ctx.fillStyle = limitColor("fail");
  ctx.lineWidth = 4 * ratio;
  ctx.lineCap = "round";
  for (const run of points.runs) {
    if (run.length === 0) {
      continue;
    }
    ctx.beginPath();
    ctx.moveTo(...at(run[0]));
    run.forEach((index) => ctx.lineTo(...at(index)));
    ctx.stroke();
  }
  if (points.worst !== null) {
    const [x, y] = at(points.worst);
    const size = 6 * ratio;
    ctx.beginPath();
    ctx.moveTo(x, y - size);
    ctx.lineTo(x + size, y);
    ctx.lineTo(x, y + size);
    ctx.lineTo(x - size, y);
    ctx.fill();
  }
  ctx.restore();
}

/** With the decimals the step needs, so neighbouring ticks never read the same. */
export function tickTexts(splits: number[], step: number): string[] {
  let decimals = 0;
  // The tolerance, relative to the step, absorbs the binary rounding of 0.1.
  while (decimals < 12 && Math.abs(step * 10 ** decimals - Math.round(step * 10 ** decimals)) > 1e-6 * step * 10 ** decimals) {
    ++decimals;
  }
  return splits.map((value) => numberText(value.toFixed(decimals)));
}

/** Ticks at 1, 2 and 5 in each decade, fewer where they do not fit; within less than half a decade, none of its own. */
export function logSplits(min: number, max: number, most: number): number[] {
  const from = Math.floor(Math.log10(min));
  const to = Math.ceil(Math.log10(max));
  for (const steps of [[1, 2, 3, 4, 5, 6, 7, 8, 9], [1, 2, 5], [1]]) {
    const splits = Array.from({ length: to - from + 1 }, (_, at) => from + at)
      .flatMap((decade) => steps.map((step) => Number(`${step}e${decade}`)))
      .filter((value) => value >= min && value <= max);
    // still too many decades: every second, third, ...
    if (splits.length <= most || steps.length === 1) {
      return splits.filter((_, at) => at % Math.max(1, Math.ceil(splits.length / most)) === 0);
    }
  }
  return [];
}

interface PointTable {
  final: boolean;
  columns: string[];
  rows: (number | string | boolean | null)[][];
}

/** The rows of the peak lists on the device's trace, in the frame's x unit; `color` of the first channel is 1. */
export function tablePoints(tables: PointTable[], channels: string[], shown: string[]): PlotPoint[] {
  return tables.flatMap(({ final, columns, rows }) => {
    const at = (name: string): number => columns.indexOf(name);
    return rows.flatMap((row) => {
      const x = row[at("frequency")];
      const y = row[at("level")];
      const channel = `trace[${row[at("trace")] ?? 1}]`;
      return typeof x === "number" && typeof y === "number" && shown.includes(channel) ? [{ x, y, final, color: channels.indexOf(channel) + 1 }] : [];
    });
  });
}

/** The pointer in the units `posToVal` and `valToPos` take: CSS pixels from the plot area's corner (`bbox` is in canvas pixels). */
export function plotPoint(plot: uPlot, event: { clientX: number; clientY: number }): { px: number; py: number } {
  const area = plot.over.getBoundingClientRect();
  return { px: event.clientX - area.left, py: event.clientY - area.top };
}

/** Within 8 px in x at any height: on a noisy trace the point jumps with every sweep. */
export function nearestMarker(markers: { id: string; px: number; py?: number }[], px: number, py = 0): string {
  let best = "";
  let bestDx = 8;
  let bestDy = Infinity;
  for (const marker of markers) {
    const dx = Math.abs(marker.px - px);
    const dy = Math.abs((marker.py ?? py) - py);
    if (dx < bestDx || (dx === bestDx && dy < bestDy)) {
      bestDx = dx;
      bestDy = dy;
      best = marker.id;
    }
  }
  return best;
}

/** `from`–`to` with a little room, within the data as a drag would be; null where the window misses the data. */
export function zoomWindow(from: number, to: number, xs: ArrayLike<number>): { min: number; max: number } | null {
  if (xs.length === 0 || to < xs[0] || from > xs[xs.length - 1]) {
    return null;
  }
  const margin = 0.02 * (to - from);
  return { min: Math.max(xs[0], from - margin), max: Math.min(xs[xs.length - 1], to + margin) };
}

/** A new window of the data refits and drops the zoom; the frames between keep it. Returns the window now fitted. */
export function setDataKeepingZoom(plot: uPlot, data: uPlot.AlignedData, fitted: [number, number]): [number, number] {
  const xs = data[0];
  const extent: [number, number] = [xs[0] as number, xs[xs.length - 1] as number];
  const { min, max } = plot.scales.x;
  if (fitted[0] !== extent[0] || fitted[1] !== extent[1] || min === undefined || max === undefined || (min === extent[0] && max === extent[1])) {
    plot.setData(data);
  } else {
    // setScale commits the redraw.
    plot.setData(data, false);
    plot.setScale("x", { min, max });
  }
  return extent;
}

/** The plot takes the size of its box; returns what stops that. */
export function fitToBox(box: HTMLElement | null, plot: () => uPlot | null): () => void {
  const observer = new ResizeObserver(() => {
    if (box !== null) {
      plot()?.setSize({ width: box.clientWidth, height: box.clientHeight });
    }
  });
  if (box !== null) {
    observer.observe(box);
  }
  return () => observer.disconnect();
}

/** A scale's range with where the plot area stands, for the axis control. */
export function shownRange(plot: uPlot | null, scale: string): (Range & { top: number; height: number }) | null {
  const { min, max } = plot?.scales[scale] ?? {};
  return plot === null || min === undefined || max === undefined ? null : { min, max, top: plot.over.offsetTop, height: plot.over.clientHeight };
}

/** Sizes a canvas to `width` x `height` CSS pixels at the screen's ratio, cleared; null while it has no size. */
export function prepareCanvas(element: HTMLCanvasElement, area: { width: number; height: number }): CanvasRenderingContext2D | null {
  if (area.width === 0 || area.height === 0) {
    return null;
  }
  const ratio = pixelRatio();
  element.width = Math.round(area.width * ratio);
  element.height = Math.round(area.height * ratio);
  element.style.width = `${area.width}px`;
  element.style.height = `${area.height}px`;
  const context = element.getContext("2d");
  context?.setTransform(ratio, 0, 0, ratio, 0, 0);
  context?.clearRect(0, 0, area.width, area.height);
  return context;
}
