// The spectrum plot: axis labels and drawing a trace on a 2D canvas.
import type { Trace } from "./api.ts";
import type { MarkerRow } from "./markers.ts";
import type { Band, LimitSpec, LimitValue } from "./measure.ts";

export const divisions = 10;

const frequencyUnits: [number, string][] = [
  [1e9, "GHz"],
  [1e6, "MHz"],
  [1e3, "kHz"],
  [1, "Hz"],
];

// Picks the unit of a frequency by its size.
function frequencyUnit(hz: number): [number, string] {
  return frequencyUnits.find(([scale]) => Math.abs(hz) >= scale) ?? [1, "Hz"];
}

// Writes a frequency in its own unit, e.g. "433.92 MHz", rounded to the power of ten at or below a resolution when one is given.
export function formatFrequency(hz: number, resolutionHz = 0): string {
  const [scale, unit] = frequencyUnit(hz);
  const step = resolutionHz > 0 ? 10 ** Math.floor(Math.log10(resolutionHz)) : 0;
  const rounded = step > 0 ? Math.round(hz / step) * step : hz;
  return `${Number((rounded / scale).toPrecision(8))} ${unit}`;
}

// The frequency step between a trace's points, 0 for fewer than two points.
export function pointSpacing(header: { start_hz: number; stop_hz: number; points: number } | undefined): number {
  return header === undefined || header.points < 2 ? 0 : (header.stop_hz - header.start_hz) / (header.points - 1);
}

// The frequency axis of a trace: its applied center and span when the trace lies within them (an FFT trace ends one bin below the span's
// top), else the trace's own start and stop.
export function axisRange(header: { start_hz: number; stop_hz: number; applied?: Record<string, unknown> }): { startHz: number; stopHz: number } {
  const center = header.applied?.center_hz;
  const span = header.applied?.span_hz;
  if (typeof center === "number" && typeof span === "number" && span > 0) {
    const startHz = center - span / 2;
    const stopHz = center + span / 2;
    const slack = span * 1e-9;
    if (header.start_hz >= startHz - slack && header.stop_hz <= stopHz + slack) {
      return { startHz, stopHz };
    }
  }
  return { startHz: header.start_hz, stopHz: header.stop_hz };
}

// The ticks of the frequency axis: multiples of 1, 2 or 5 times a power of ten, at most `target` of them, labeled in one unit with the
// decimals that tell them apart.
export function frequencyAxis(startHz: number, stopHz: number, target = divisions): { unit: string; ticks: { hz: number; label: string }[] } {
  const [scale, unit] = frequencyUnit(Math.max(Math.abs(startHz), Math.abs(stopHz)));
  if (!(stopHz > startHz)) {
    return { unit, ticks: [] };
  }
  const raw = (stopHz - startHz) / Math.max(target, 1);
  const power = 10 ** Math.floor(Math.log10(raw));
  const step = [1, 2, 5, 10].map((factor) => factor * power).find((candidate) => candidate >= raw * (1 - 1e-9)) as number;
  const decimals = Math.max(0, Math.ceil(-Math.log10(step / scale) - 1e-9));
  const ticks = [];
  for (let index = Math.ceil(startHz / step - 1e-9); index * step <= stopHz * (1 + 1e-12) + 1e-9; ++index) {
    ticks.push({ hz: index * step, label: ((index * step) / scale).toFixed(decimals) });
  }
  return { unit, ticks };
}

// Labels the divisions of the level axis from the reference level at the top down.
export function levelAxis(referenceLevel: number, scaleDb: number): string[] {
  return Array.from({ length: divisions + 1 }, (_, index) => String(Number((referenceLevel - index * scaleDb).toFixed(2))));
}

// Writes a level unit of the API as people read it.
export function unitName(unit: string): string {
  return { dbm: "dBm", dbfs: "dBFS", dbmv: "dBmV", dbuv: "dBµV", db: "dB" }[unit] ?? unit;
}

// What the plot draws besides the trace and the markers: measurement bands, limit lines with their tests, a reference trace dimmed.
export interface Overlays {
  bands: Band[];
  limits: { spec: LimitSpec; value?: LimitValue }[];
  reference?: { start_hz: number; stop_hz: number; levels: ArrayLike<number> };
}

export interface View {
  referenceLevel: number;
  scaleDb: number;
  unit: string;
}

const margin = { left: 56, right: 28, top: 12, bottom: 40 };

// Turns a horizontal position on the canvas, in CSS pixels, into a frequency; undefined outside the plot.
export function frequencyAtX(x: number, width: number, startHz: number, stopHz: number): number | undefined {
  const fraction = (x - margin.left) / (width - margin.left - margin.right);
  return fraction < 0 || fraction > 1 ? undefined : startHz + fraction * (stopHz - startHz);
}

// Tells whether a position on the canvas is inside the plot's rectangle.
export function isInPlot(x: number, y: number, width: number, height: number): boolean {
  return x >= margin.left && x <= width - margin.right && y >= margin.top && y <= height - margin.bottom;
}

// Draws the grid, the axes, the trace and the markers, in CSS pixels.
export function drawPlot(
  context: CanvasRenderingContext2D,
  width: number,
  height: number,
  trace: Trace | undefined,
  view: View,
  markers: MarkerRow[],
  overlays: Overlays = { bands: [], limits: [] },
): void {
  const style = getComputedStyle(context.canvas);
  const plotWidth = width - margin.left - margin.right;
  const plotHeight = height - margin.top - margin.bottom;
  context.clearRect(0, 0, width, height);
  context.font = "12px system-ui, sans-serif";
  context.lineWidth = 1;
  context.strokeStyle = style.getPropertyValue("--grid");
  context.fillStyle = style.getPropertyValue("--text");
  context.beginPath();
  for (let index = 0; index <= divisions; ++index) {
    const y = Math.round(margin.top + (plotHeight * index) / divisions) + 0.5;
    context.moveTo(margin.left, y);
    context.lineTo(margin.left + plotWidth, y);
  }
  context.stroke();

  context.textAlign = "right";
  context.textBaseline = "middle";
  levelAxis(view.referenceLevel, view.scaleDb).forEach((label, index) => {
    context.fillText(label, margin.left - 6, margin.top + (plotHeight * index) / divisions);
  });
  context.save();
  context.translate(margin.left - 44, margin.top + plotHeight / 2);
  context.rotate(-Math.PI / 2);
  context.textAlign = "center";
  context.fillText(unitName(view.unit), 0, 0);
  context.restore();
  if (trace === undefined) {
    return;
  }
  const { header, levels } = trace;

  const { startHz, stopHz } = axisRange(header);
  const toX = (frequencyHz: number) => margin.left + (plotWidth * (frequencyHz - startHz)) / (stopHz - startHz);
  const axis = frequencyAxis(startHz, stopHz, Math.min(divisions, Math.floor(plotWidth / 70)));
  context.textAlign = "center";
  context.textBaseline = "top";
  context.beginPath();
  for (const { hz, label } of axis.ticks) {
    const x = Math.round(toX(hz)) + 0.5;
    context.moveTo(x, margin.top);
    context.lineTo(x, margin.top + plotHeight);
    context.fillText(label, toX(hz), margin.top + plotHeight + 6);
  }
  context.stroke();
  context.fillText(axis.unit, margin.left + plotWidth / 2, margin.top + plotHeight + 22);

  const bottom = view.referenceLevel - divisions * view.scaleDb;
  const toY = (level: number) => margin.top + (plotHeight * (view.referenceLevel - level)) / (view.referenceLevel - bottom);
  context.save();
  context.beginPath();
  context.rect(margin.left, margin.top, plotWidth, plotHeight);
  context.clip();
  context.textAlign = "left";
  context.textBaseline = "top";
  overlays.bands.forEach((band, index) => {
    context.globalAlpha = 0.15;
    context.fillStyle = style.getPropertyValue("--band");
    context.fillRect(toX(band.startHz), margin.top, Math.max(toX(band.stopHz) - toX(band.startHz), 1), plotHeight);
    context.globalAlpha = 1;
    context.fillText(band.label, toX(band.startHz) + 3, margin.top + plotHeight - 18 - 14 * index);
  });
  const drawLevels = (values: ArrayLike<number>, startHz: number, stopHz: number, alpha: number) => {
    const step = values.length > 1 ? (stopHz - startHz) / (values.length - 1) : 0;
    context.globalAlpha = alpha;
    context.beginPath();
    for (let index = 0; index < values.length; ++index) {
      const x = toX(startHz + index * step);
      const y = toY(values[index] as number);
      if (index === 0) {
        context.moveTo(x, y);
      } else {
        context.lineTo(x, y);
      }
    }
    context.stroke();
  };
  context.lineWidth = 1.5;
  if (overlays.reference !== undefined) {
    context.strokeStyle = style.getPropertyValue("--muted");
    drawLevels(overlays.reference.levels, overlays.reference.start_hz, overlays.reference.stop_hz, 0.6);
  }
  context.strokeStyle = style.getPropertyValue("--trace");
  if (trace.negativeLevels !== undefined) {
    drawLevels(trace.negativeLevels, header.start_hz, header.stop_hz, 0.4);
  }
  drawLevels(levels, header.start_hz, header.stop_hz, 1);
  context.globalAlpha = 1;
  for (const { spec, value } of overlays.limits) {
    const color = style.getPropertyValue(value?.pass === false ? "--error" : "--pass");
    context.strokeStyle = color;
    context.beginPath();
    spec.points.forEach((point, index) => (index === 0 ? context.moveTo(toX(point.frequency_hz), toY(point.level)) : context.lineTo(toX(point.frequency_hz), toY(point.level))));
    context.stroke();
    context.fillStyle = color;
    for (const failure of value?.failures ?? []) {
      context.fillRect(toX(failure.start_hz) - 1, margin.top, Math.max(toX(failure.stop_hz) - toX(failure.start_hz), 0) + 2, 4);
    }
    const last = spec.points.at(-1);
    if (last !== undefined) {
      context.textAlign = "right";
      context.textBaseline = "bottom";
      context.fillText(`${spec.name} ${value === undefined ? "" : value.pass ? "PASS" : "FAIL"}`, toX(last.frequency_hz) - 3, toY(last.level) - 2);
    }
  }

  context.fillStyle = style.getPropertyValue("--marker");
  context.textAlign = "center";
  context.textBaseline = "bottom";
  for (const marker of markers) {
    if (marker.frequency_hz === undefined || marker.level === undefined || stopHz <= startHz) {
      continue;
    }
    const x = toX(marker.frequency_hz);
    const y = toY(marker.level);
    context.beginPath();
    context.moveTo(x, y - 2);
    context.lineTo(x - 5, y - 11);
    context.lineTo(x + 5, y - 11);
    context.closePath();
    context.fill();
    context.fillText(marker.name, x, y - 12);
  }
  context.textAlign = "left";
  context.textBaseline = "top";
  markers.forEach((marker, index) => context.fillText(marker.label, margin.left + 8, margin.top + 6 + index * 16));
  context.restore();
}

// Reads a number as people type it: "100e6", "433.92M", "10 k"; NaN for anything else.
export function parseNumber(text: string): number {
  const match = /^\s*([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)\s*([kMG]?)\s*$/.exec(text);
  if (match === null) {
    return Number.NaN;
  }
  const scale = { "": 1, k: 1e3, M: 1e6, G: 1e9 }[match[2] ?? ""] ?? 1;
  return Number(match[1]) * scale;
}
