/** Limit lines and ripple tables: editing, drawing and their verdicts. */

import { axisValues, type LimitPiece } from "./plot";
import type { SchemaJson } from "./panel";
import type { DecodedChannel, DecodedFrame } from "./protocol";
import { numberText, nextId } from "./format";
import { s_formats, sFormatUnit, type LimitPoint, type LimitSetting, type RippleTableSetting, type LimitEntry, type LimitsReport, type RippleReport, type LimitCorner } from "./measure";
import { plotX, formatNumber, cornerNumber } from "./readout";

export const nextRippleId = (tables: RippleTableSetting[]): string => nextId("R", tables);

/** `T1 · Log mag · 2 bands` */
export function rippleSummary(table: RippleTableSetting, trace = `T${table.trace_no ?? 1}`): string {
  const label = s_formats.find((candidate) => candidate.id === (table.format ?? "logmag"))?.label ?? "Log mag";
  const bands = table.bands.length;
  return [trace, label, `${bands} ${bands === 1 ? "band" : "bands"}`].join(" · ");
}

/** In the plot's x unit; undefined for a line without failing ranges. */
export function failingOf(entry: LimitEntry | undefined, unit: string): { ranges: [number, number][]; worst: number | null } | undefined {
  if (entry?.passed !== false || entry.ranges === undefined) {
    return undefined;
  }
  return {
    ranges: entry.ranges.map(([from, to]): [number, number] => [plotX(from, unit), plotX(to, unit)]),
    worst: entry.worst_x === undefined ? null : plotX(entry.worst_x, unit),
  };
}

/** A tenth of the window after the last point; for a line that already reaches the end, the middle of its last segment. */
export function addLimitPoint(points: LimitPoint[], from: number, to: number): LimitPoint[] {
  const last = points[points.length - 1];
  if (last.x < to) {
    return [...points, { x: Math.min(to, last.x + (to - from) / 10), y: last.y }];
  }
  const before = points[points.length - 2] ?? { x: from, y: last.y };
  return [...points.slice(0, -1), { x: (before.x + last.x) / 2, y: (before.y + last.y) / 2 }, last];
}

export const nextLimitId = (lines: LimitSetting[]): string => nextId("L", lines);

/** Of a new line: dB for S-parameters; the display's own unit before the first frame. */
export function lineUnit(channel: Pick<DecodedChannel, "unit" | "complex"> | undefined, sParameters: boolean, displayUnit: string | undefined): string {
  return (channel?.complex ?? sParameters) ? "dB" : channel?.unit || displayUnit || "dBm";
}

/** `from`…`to` in the frame's x unit. */
export function newLimit(lines: LimitSetting[], from: number, to: number, unit: string, level = 0): LimitSetting {
  return { id: nextLimitId(lines), kind: "upper", points: [{ x: from, y: level }, { x: to, y: level }], interp: "lin", unit };
}

/** The next ten dB above the trace, under the reference level; in a linear unit the trace's own maximum. */
export function limitLevel(values: Iterable<number>, unit: string, reference?: number): number {
  let top = -Infinity;
  for (const value of values) {
    top = value > top ? value : top; // NaN compares false
  }
  if (!Number.isFinite(top)) {
    return 0;
  }
  if (!unit.startsWith("dB")) {
    return top;
  }
  return Math.min(Math.floor(top / 10) * 10 + 10, (reference ?? Infinity) - 5);
}

type LineChannel = Pick<DecodedChannel, "unit" | "complex" | "values">;

/** `reference` "" takes the reference away. */
export type LimitChange = Partial<Pick<LimitSetting, "format" | "trace_no" | "channel">> & { reference?: string };

/** The line's unit follows its reference, format and trace; offsets and levels are not the same numbers, so a switch starts anew. */
export function referLimit(line: LimitSetting, change: LimitChange, channel: LineChannel | undefined): Partial<LimitSetting> {
  const { reference, ...rest } = change;
  const relative = reference === undefined ? line.relative === true : reference !== "";
  const format = change.format ?? line.format;
  let unit = line.unit;
  if (relative) {
    unit = "dB";
  } else if (channel?.complex ?? format !== undefined) {
    unit = sFormatUnit(format ?? "logmag");
  } else if (channel !== undefined) {
    unit = channel.unit || "dBm";
  }
  const patch: Partial<LimitSetting> = { ...rest, unit };
  if (reference !== undefined) {
    patch.relative = relative || undefined;
    patch.reference = reference || undefined;
    if (relative !== (line.relative === true)) {
      const level = relative || channel === undefined || channel.complex ? 0 : limitLevel(channel.values, unit);
      patch.points = line.points.map((point) => ({ x: point.x, y: level }));
    }
  }
  return patch;
}

/** `Upper · T1 · dBm · 2 points` */
export function limitSummary(line: LimitSetting, trace = `T${line.trace_no ?? 1}`): string {
  const parts = [line.kind === "lower" ? "Lower" : "Upper", trace, line.unit, `${line.points.length} points`];
  if (line.relative === true) {
    parts.push(line.reference === "ref_level" ? "rel. ref level" : `rel. ${line.reference ?? ""}`);
  }
  return parts.join(" · ");
}

/** One per pair of the line's points; x and shiftX as in `sampleLimitLine`. All open without a verdict. */
export function limitPieces(line: LimitSetting, entry: LimitEntry | undefined, unit: string, shiftX = 0): LimitPiece[] {
  const shift = plotX(shiftX, unit);
  return line.points.slice(1).map((point, at) => ({ from: plotX(line.points[at].x, unit) + shift, to: plotX(point.x, unit) + shift, state: entry?.segments?.[at]?.state ?? null }));
}

/** Where a relative line stands is the server's: no shift, no reference, no line. */
export function lineShift(line: LimitSetting, entry: LimitEntry | undefined): [number, number] | null {
  const [x, y] = line.relative === true ? (entry?.shift ?? []) : [0, 0];
  return typeof x === "number" && typeof y === "number" ? [x, y] : null;
}

/** NaN where the line does not reach; shiftX is in the frame's x unit. */
export function sampleLimitLine(line: LimitSetting, xs: ArrayLike<number>, unit: string, shiftX = 0, shiftY = 0): number[] {
  const points = line.points.map((point) => ({ x: plotX(point.x, unit), y: point.y }));
  const shift = plotX(shiftX, unit);
  const log = line.interp === "log";
  return Array.from(xs, (x) => {
    const relative = x - shift;
    const last = points[points.length - 1];
    if (relative < points[0].x || relative > last.x) {
      return NaN; // outside the line's x range: no extrapolation
    }
    let index = 0;
    while (index + 2 < points.length && points[index + 1].x <= relative) {
      ++index;
    }
    const left = points[index];
    const right = points[index + 1];
    const span = log ? Math.log(right.x) - Math.log(left.x) : right.x - left.x;
    if (log && (relative <= 0 || left.x <= 0)) {
      return NaN;
    }
    if (span === 0) {
      return left.y + shiftY;
    }
    const offset = log ? Math.log(relative) - Math.log(left.x) : relative - left.x;
    return left.y + ((right.y - left.y) * offset) / span + shiftY;
  });
}

/** `inf` and `-inf` become the infinities, anything else NaN. */
function marginNumber(value: number | string | undefined): number | undefined {
  if (value === undefined) {
    return undefined;
  }
  return typeof value === "number" ? value : formatNumber(value);
}

/** The worst margin of each unit: margins of different units are not compared. */
export function worstLimits(report: LimitsReport | null | undefined): LimitCorner[] {
  const worst = new Map<string, LimitCorner>();
  for (const line of report?.lines ?? []) {
    const margin = marginNumber(line.worst_margin);
    if (margin === undefined || Number.isNaN(margin)) {
      continue;
    }
    const unit = marginUnit(line.unit ?? "");
    if (margin < (worst.get(unit)?.worst ?? Infinity) || !worst.has(unit)) {
      worst.set(unit, { passed: line.passed !== false, worst: margin, unit });
    }
  }
  return [...worst.values()];
}

/** dB between two levels */
function marginUnit(unit: string): string {
  return unit.startsWith("dB") ? "dB" : unit;
}

function skippedText(entries: { id: string; name: string; passed?: boolean; reason: string }[]): string {
  return entries
    .filter((entry) => entry.passed === undefined)
    .map((entry) => `${entry.name === "" ? entry.id : entry.name} not evaluated: ${entry.reason}`)
    .join("; ");
}

export function limitTooltip(report: LimitsReport): string {
  const failed = report.lines.filter((line) => line.passed === false);
  if (failed.length === 0) {
    return report.passed === undefined ? skippedText(report.lines) : "limit lines pass";
  }
  return failed
    .map((line) => {
      const name = line.name === "" ? line.id : line.name;
      const margin = marginNumber(line.worst_margin);
      const unit = line.unit === undefined || line.unit === "" ? "" : ` ${marginUnit(line.unit)}`;
      const text = margin === undefined || Number.isNaN(margin) ? "" : ` ${cornerNumber(margin)}${unit}`;
      return `${name} fails${text}`;
    })
    .join("; ");
}

export function rippleTooltip(report: RippleReport): string {
  const failed: string[] = [];
  report.tables.forEach((table) => {
    (table.bands ?? []).forEach((band, index) => {
      if (band.passed !== false) {
        return;
      }
      const name = table.name === "" ? table.id : table.name;
      failed.push(`band ${index + 1} of ${name} fails${measuredText(band.measured, table.unit)}`);
    });
  });
  if (failed.length === 0) {
    return report.passed === undefined ? skippedText(report.tables) : "ripple bands pass";
  }
  return failed.join("; ");
}

function measuredText(value: number | string | undefined, unit: string | undefined): string {
  if (value === undefined) {
    return "";
  }
  const suffix = unit === undefined || unit === "" ? "" : ` ${unit}`;
  if (typeof value !== "number") {
    const symbol = value === "inf" ? "∞" : value === "-inf" ? "−∞" : "—";
    return ` ${symbol}${suffix}`;
  }
  return ` ${numberText(value.toFixed(2))}${suffix}`;
}

/** The shown window: the frame's axis, else the schema's. */
export function windowEdges(schema: SchemaJson | null | undefined, values: Readonly<Record<string, unknown>>, frame: DecodedFrame | null): [number, number] {
  const xs = frame === null ? [] : axisValues(frame.header.x);
  const edge = (side: "start" | "stop"): number => {
    const id = schema?.parameters?.find((parameter) => parameter.tag === `spectrum.${side}`)?.id;
    const value = id === undefined ? undefined : values[id];
    return typeof value === "number" ? value : 0;
  };
  return [xs[0] ?? edge("start"), xs[xs.length - 1] ?? edge("stop")];
}
