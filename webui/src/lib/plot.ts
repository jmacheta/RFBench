/**
 * Plot data: a decoded frame becomes the x values, the axis units and one series per channel, the provenance becomes
 * one line, and a frame is stale while its settings sequence is older than the last write's. Pure functions, no Svelte
 * and no uPlot.
 */

import { levelRange, niceRange, type Range } from "./axis";
import { display_digits, formatQuantity, formatValue, numberText, pointSpacing } from "./format";
import type { MeasureHeader, MeasurementArt, Readout } from "./measure";
import type { Axis, DecodedChannel, DecodedFrame } from "./protocol";
import type { JsonValue, SchemaJson } from "./panel";
import { plot_axis_size, plot_label_size } from "./waterfall";

/** The family of every text drawn on a canvas, which reads no custom property: the UI's own. */
export const plot_font = '"RFBench Sans", system-ui, sans-serif';

// The pixels a unit of the plot takes while a picture is drawn; null while the page draws itself.
let picture_ratio: number | null = null;

/** Whether a picture is being drawn, not the page. */
export const drawingPicture = (): boolean => picture_ratio !== null;

/** The canvas pixels one CSS pixel takes: the display's, or the picture's while one is drawn. */
export const pixelRatio = (): number => picture_ratio ?? (window.devicePixelRatio || 1);

/** How much larger than on screen uPlot, which knows only the display's ratio, has to be told to draw. */
export const pictureScale = (): number => pixelRatio() / (window.devicePixelRatio || 1);

/**
 * Draws a picture for a file with the code that draws the screen: in the light colours and at a pixel ratio of its own.
 *
 * @param ratio the pixels of a unit
 * @param draw draws the picture; it must not wait for anything, so that the page is never painted in between
 *
 * @return what `draw` gives
 */
export function inPicture<T>(ratio: number, draw: () => T): T {
  const root = document.documentElement;
  const scheme = root.dataset.scheme;
  picture_ratio = ratio;
  root.dataset.scheme = "light";
  try {
    return draw();
  } finally {
    picture_ratio = null;
    root.dataset.scheme = scheme;
  }
}

/** One colour of the scheme in force (src/styles.css), or `fallback` while the property is not set. */
export function cssColor(name: string, fallback: string): string {
  const value = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  return value === "" ? fallback : value;
}

/** The colour a series is drawn in: its own, or its slot of the six. */
export const seriesColor = (series: PlotSeries, index: number): string => series.stroke ?? cssColor(`--uplot-trace-${series.color ?? (index % 6) + 1}`, "#0057b8");

/** The name of a drawn line: a limit line's id, a trace's or a memory's name, else the channel. */
export const seriesName = (series: PlotSeries): string => series.name ?? series.id.replace(/^line:/, "");

/** What an axis shows, by its unit. */
const quantity_names: [RegExp, string][] = [
  [/^[kMG]?Hz$/, "Frequency"],
  [/^[mµnp]?s$/, "Time"],
  [/^[mc]?m$/, "Distance"],
  [/^°$/, "Phase"],
  [/^(dB|V|W|FS|[mµ][VW])/, "Level"],
];

/**
 * The title of an axis: what it shows and the unit, `Frequency (MHz)`.
 *
 * @param unit the axis unit; "" for a bare number
 * @param name what it shows, where the unit does not tell it
 *
 * @return the title; the unit alone where neither tells what the axis shows
 */
export function axisTitle(unit: string, name = quantity_names.find(([pattern]) => pattern.test(unit))?.[1] ?? ""): string {
  return name === "" ? unit : unit === "" ? name : `${name} (${unit})`;
}

/**
 * The look every plot axis shares, as uPlot options: the fonts, the ticks and the room for labels.
 *
 * @param side "x" for the axis below the plot
 * @param grid the grid colour, null for an axis that draws none
 * @param color the colour of the ticks and texts
 *
 * @return the options
 */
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

/** One plotted channel: its id, the unit of its y axis and its values; a memory line is dashed. */
export interface PlotSeries {
  id: string;
  unit: string;
  values: Float64Array;
  raw?: boolean; // true when the values are the channel's own float32 data (a real channel); a complex channel's magnitude is computed
  dashed?: boolean;
  color?: number; // the trace colour slot, 1–6; unset cycles the colours by position
  name?: string; // what the plot calls the line where that is not its id
  stroke?: string; // an explicit stroke colour, for the limit lines whose colour is their verdict
  failing?: Failing; // where the trace fails a limit line
}

/** Where a trace fails a limit line, in the plot's x unit: the failing x ranges and the x of the worst margin. */
export interface Failing {
  ranges: [number, number][];
  worst: number | null;
}

/** The plot data of one frame: the x values with their unit, and one series per channel. */
export interface PlotData {
  x: Float64Array;
  xUnit: string;
  series: PlotSeries[];
}

/** A marker point drawn on a plot: its name, position in the plot's x unit and level, an N dB down's crossings and a noise density. */
export interface PlotMarker {
  id: string;
  x: number;
  y: number;
  left?: number;
  right?: number;
  noise?: number;
  unit?: string;
}

/** One plot of a trace view: what it draws and what a click or a key on it acts on. */
export interface PlotUnit {
  key: string; // its identity across frames and layouts
  trace?: number; // the layer-2 trace the split plot draws; unset in the overlay, where a new marker sits on trace 1
  data: PlotData;
  axis: { min: number; max: number } | null; // the fixed level range, null to scale to the data
  markers: PlotMarker[]; // the markers drawn on it, in the plot's x unit
  art?: MeasurementArt | null; // the measurement's bands, lines and marks on it, in the plot's x unit
  memoryNames: { slot: string; x: number; y: number }[]; // the shown memories named at their line's last point
  xs: number[]; // the frame's x values, one per point, in its x unit
  readouts: Readout[]; // the drawn frame's marker readouts
  logX?: boolean; // a log x axis in whole decades, its ticks in SI units: L(f) against the offset
}

/** The SI prefixes a Hz axis scales to, smallest first. */
const frequency_scales: { factor: number; unit: string }[] = [
  { factor: 1, unit: "Hz" },
  { factor: 1e3, unit: "kHz" },
  { factor: 1e6, unit: "MHz" },
  { factor: 1e9, unit: "GHz" },
];

/**
 * The x values of an axis: its points, or `count` evenly spaced values from start to stop.
 *
 * @param axis the frame's x axis
 *
 * @return the x values; an empty array when the axis holds none
 */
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

/**
 * Scales a Hz axis to the largest prefix whose values stay below 1000; any other unit passes through.
 *
 * @param values the axis values in the given unit
 * @param unit the axis unit
 *
 * @return the scaled values and the scaled unit
 */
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

/** The SI prefixes a seconds or metres axis shows its ticks in, largest unit first. */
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

/**
 * The display scale of a seconds or metres axis: the prefix whose unit keeps the largest value's mantissa at least 1, so
 * the ticks and the axis label read `20 ns` rather than a raw `0.00000002 s` the axis's own number formatter rounds to
 * `0`. The seconds' prefixes are 1000× apart and the metres' 100× then 10×, so the chosen unit lands the mantissa at
 * least 1. The plot's values stay in the raw
 * unit — only the ticks and the label take this prefix, because the readout, the fault marks and the specs' x attributes
 * read the raw seconds or metres. Any other unit passes through unscaled.
 *
 * @param values the axis values in the given unit
 * @param unit the axis unit, `s` or `m`
 *
 * @return the factor to divide the ticks by and the unit to label the axis with
 */
export function axisScale(values: Float64Array | number[], unit: string): { factor: number; unit: string } {
  const table = unit === "s" ? time_scales : unit === "m" ? length_scales : null;
  if (table === null) {
    return { factor: 1, unit };
  }
  let max = 0;
  for (const value of values) {
    max = Math.max(max, Math.abs(value));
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

/**
 * The values of one channel: a complex channel becomes its magnitude in dB, 10·log10(re² + im²).
 *
 * @param channel the decoded channel
 *
 * @return the values as float64, one per point
 */
export function channelValues(channel: DecodedChannel): Float64Array {
  if (!channel.complex) {
    return Float64Array.from(channel.values);
  }
  const values = new Float64Array(channel.values.length / 2);
  for (let index = 0; index < values.length; ++index) {
    const re = channel.values[2 * index];
    const im = channel.values[2 * index + 1];
    values[index] = 10 * Math.log10(re * re + im * im);
  }
  return values;
}

/**
 * The plot data of one frame, or null when the frame is not plotted: 2-D frames carry a y axis and are not plotted.
 *
 * @param frame the decoded frame
 *
 * @return the plot data, or null for a frame with a y axis
 */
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

/**
 * The overlay's series selection: every shown trace's delivered channel in trace order, then the frame's raw
 * channels — the ones the processed frame appended — minus the hidden device traces' channels. A shown trace's series
 * carries its trace number as its colour, the raw channels cycle the colours from `cycleStart`, and `next` is the
 * colour the line after them (a memory's) takes. Without a processed frame the device's channels go as they are,
 * uncoloured, and `traceIds` is empty. The overlay plot draws these series and the CSV export heads its columns with
 * them.
 *
 * @param data the frame's plot data
 * @param header the frame's measure header, or null without a processed frame
 * @param shown the shown trace numbers
 * @param hiddenDev the channels of the device traces the tiles do not draw
 * @param cycleStart the colour the appended raw channels start at
 *
 * @return the selected series, the trace numbers whose channels they are, and the next free colour
 */
export function overlaySelection(
  data: PlotData,
  header: MeasureHeader | null,
  shown: number[],
  hiddenDev: Set<string>,
  cycleStart: number,
): { series: PlotSeries[]; traceIds: number[]; next: number } {
  const series: PlotSeries[] = [];
  const traceIds: number[] = [];
  if (header === null) {
    series.push(...data.series.filter((candidate) => !hiddenDev.has(candidate.id)));
    return { series, traceIds, next: cycleStart };
  }
  const entries = header.traces;
  for (const id of shown) {
    const index = entries.findIndex((entry) => entry.id === id);
    if (index >= 0 && data.series[index] !== undefined) {
      series.push({ ...data.series[index], color: id, name: `T${id}` });
      traceIds.push(id);
    }
  }
  let next = cycleStart;
  for (const raw of data.series.slice(entries.length)) {
    if (hiddenDev.has(raw.id)) {
      continue;
    }
    series.push({ ...raw, color: next });
    next = (next % 6) + 1;
  }
  return { series, traceIds, next };
}

/** The distance of two points of a frame, 0 without a frame: what a read-out of its x resolves. */
export function frameStep(frame: DecodedFrame | null): number {
  return frame === null ? 0 : pointSpacing(axisValues(frame.header.x));
}

/** The labels and units of the entries the server adds to a spectrum it computes from IQ; no parameter carries them. */
export const computed: Record<string, { label: string; unit?: string }> = {
  "fft.rbw": { label: "RBW", unit: "Hz" },
  "fft.enbw_ratio": { label: "ENBW ratio" },
  "fft.detector": { label: "FFT detector" },
  "fft.window": { label: "Window" },
  "fft.size": { label: "FFT size" },
  "fft.averages": { label: "FFTs" },
};

/**
 * The provenance of a frame as one line of `label value unit` entries; the labels and units come from the schema where
 * the id is in it, and an id the schema does not hold shows as its id without a unit.
 *
 * @param provenance the frame's provenance
 * @param schema the device schema
 *
 * @return the line, empty when the provenance is empty
 */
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

/**
 * A frame is stale while its settings sequence is older than the last write's.
 *
 * @param frameSettingsSequence the frame's settings sequence
 * @param lastWriteSequence the settings sequence of the last write
 *
 * @return true while the frame was taken under older settings
 */
export function isStale(frameSettingsSequence: number, lastWriteSequence: number): boolean {
  return frameSettingsSequence < lastWriteSequence;
}

/** The number a level-axis value holds, null when it is missing or not a finite number. */
function levelNumber(value: JsonValue | undefined): number | null {
  return typeof value === "number" && Number.isFinite(value) ? value : null;
}

/**
 * The fixed level axis of a plot: `ref_level − display_range … ref_level`, from the device values whose parameters
 * carry the tags `spectrum.ref_level` and `spectrum.display_range` — found by tag, never by id.
 *
 * @param values the device values by id
 * @param schema the device schema
 *
 * @return the y range, or null when the device does not carry both tags or a value is missing or not a number
 */
export function levelAxis(values: Record<string, JsonValue | undefined>, schema: SchemaJson): { min: number; max: number } | null {
  let ref: number | null = null;
  let range: number | null = null;
  for (const parameter of schema.parameters ?? []) {
    if (parameter.tag === "spectrum.ref_level") {
      ref = levelNumber(values[parameter.id]);
    } else if (parameter.tag === "spectrum.display_range") {
      range = levelNumber(values[parameter.id]);
    }
  }
  if (ref === null || range === null) {
    return null;
  }
  return { min: ref - range, max: ref };
}

/**
 * The stable level axis of a plot on a device without the level tags: the range of the frame's values, rounded out to
 * whole 10 dB steps, so the axis does not rescale on every frame.
 *
 * @param data the plot data of the frame the axis is taken from
 *
 * @return the y range, or null when the frame holds no values
 */
export function stableLevelAxis(data: PlotData): { min: number; max: number } | null {
  let min = Infinity;
  let max = -Infinity;
  for (const series of data.series) {
    for (const value of series.values) {
      if (!Number.isFinite(value)) {
        continue; // a point without a value
      }
      min = Math.min(min, value);
      max = Math.max(max, value);
    }
  }
  if (!Number.isFinite(min) || !Number.isFinite(max)) {
    return null;
  }
  // the `|| 0` normalises a −0 edge (what ceil of a small negative number rounds to) to 0
  return { min: (Math.floor(min / 10) * 10) || 0, max: (Math.ceil(max / 10) * 10) || 0 };
}

/**
 * The level axis a plot without a device reference level starts with: for a level (dBm, dBFS, …) 100 dB, for a ratio in dB
 * 40 dB, with headroom above the highest value; any other unit fits its values.
 *
 * @param data the plot data of the sweep the axis is taken from
 *
 * @return the y range, or null when the sweep holds no values
 */
export function defaultLevelAxis(data: PlotData): Range | null {
  let min = Infinity;
  let max = -Infinity;
  for (const series of data.series) {
    for (const value of series.values) {
      if (Number.isFinite(value)) {
        min = Math.min(min, value);
        max = Math.max(max, value);
      }
    }
  }
  if (min > max) {
    return null;
  }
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

/**
 * The failing parts of a drawn limit line: per failing range the indices of the line's points in it — the one nearest
 * to the range when the grid has none inside — and the index of the point at the worst margin.
 *
 * @param xs the line's x values, ascending
 * @param values the line's y values, NaN where it does not reach
 * @param failing the server's ranges and worst x, in the unit of `xs`
 *
 * @return the runs of point indices and the worst point's index, null without one
 */
export function failingPoints(xs: ArrayLike<number>, values: ArrayLike<number>, failing: Failing): { runs: number[][]; worst: number | null } {
  const drawn = Array.from({ length: xs.length }, (_, index) => index).filter((index) => Number.isFinite(values[index]));
  const nearest = (x: number): number | null =>
    drawn.reduce<number | null>((best, index) => (best === null || Math.abs(xs[index] - x) < Math.abs(xs[best] - x) ? index : best), null);
  const runs = failing.ranges.map(([from, to]) => {
    const inside = drawn.filter((index) => xs[index] >= from && xs[index] <= to);
    const fallback = nearest((from + to) / 2);
    return inside.length > 0 || fallback === null ? inside : [fallback];
  });
  return { runs, worst: failing.worst === null ? null : nearest(failing.worst) };
}

/**
 * Paints the failing parts of a limit line thick over it, and a diamond at the worst margin.
 *
 * @param ctx the plot's canvas context, already clipped to the plot area or not
 * @param at the canvas point of one line point
 * @param points what {@link failingPoints} returns
 * @param ratio the device pixel ratio
 */
export function drawFailing(ctx: CanvasRenderingContext2D, at: (index: number) => [number, number], points: { runs: number[][]; worst: number | null }, ratio: number): void {
  ctx.save();
  ctx.setLineDash([]);
  ctx.strokeStyle = ctx.fillStyle = "#e03131";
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

/**
 * The tick labels of an axis with the decimals its step needs, so neighbouring ticks never read the same.
 *
 * @param splits the tick values
 * @param step the distance between two ticks
 *
 * @return the labels
 */
export function tickTexts(splits: number[], step: number): string[] {
  let decimals = 0;
  // A step such as 0.25 needs two decimals; the tolerance absorbs the binary rounding of 0.1.
  while (decimals < 12 && Math.abs(step * 10 ** decimals - Math.round(step * 10 ** decimals)) > 1e-6) {
    ++decimals;
  }
  return splits.map((value) => numberText(value.toFixed(decimals)));
}
