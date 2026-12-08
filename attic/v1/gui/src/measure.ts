// Measurements, limit lines and reference traces: the lists the GUI keeps for an instrument, and what the panels and the plot show of them.
import { formatFrequency, parseNumber, unitName } from "./plot.ts";

export type MeasurementType = "channel_power" | "obw" | "snr";

// A measurement as measurements.set takes it.
export interface MeasurementSpec {
  name: string;
  type: MeasurementType;
  center_hz?: number;
  bandwidth_hz?: number;
  percent?: number;
  x_db?: number;
  noise_hz?: number;
  noise_bandwidth_hz?: number;
}

// What a measurement reads on a trace; a field it has no value for is missing.
export interface MeasurementValue {
  name: string;
  error?: string;
  power?: number;
  density?: number;
  noise_floor?: number;
  near_noise_floor?: boolean;
  bandwidth_hz?: number;
  start_hz?: number;
  stop_hz?: number;
  x_db_bandwidth_hz?: number;
  signal?: number;
  signal_hz?: number;
  noise?: number;
  snr_db?: number;
}

export interface LimitPoint {
  frequency_hz: number;
  level: number;
}

// A limit line as limits.set takes it.
export interface LimitSpec {
  name: string;
  type: "upper" | "lower";
  points: LimitPoint[];
}

// A limit line's test of a trace.
export interface LimitValue {
  name: string;
  pass: boolean;
  margin_db?: number;
  margin_hz?: number;
  failed_points: number;
  failures: { start_hz: number; stop_hz: number }[];
}

// A band the plot shades, with its label.
export interface Band {
  startHz: number;
  stopHz: number;
  label: string;
}

// Names a new item with a prefix and the first number not in use: C1, C2, …
export function nextLabel(prefix: string, names: string[]): string {
  let number = 1;
  while (names.includes(`${prefix}${number}`)) {
    ++number;
  }
  return `${prefix}${number}`;
}

// Writes what a measurement reads, with the unit of the trace.
export function describeMeasurement(spec: MeasurementSpec, value: MeasurementValue | undefined, unit: string): string {
  const level = (number: number | undefined, suffix = "") => (number === undefined ? "–" : `${number.toFixed(2)} ${unitName(unit)}${suffix}`);
  if (value?.error !== undefined) {
    return value.error;
  }
  switch (spec.type) {
    case "channel_power":
      return `${level(value?.power)} · ${level(value?.density, "/Hz")}${value?.near_noise_floor === true ? " · near the noise floor" : ""}`;
    case "obw": {
      const width = (hz: number) => formatFrequency(hz, hz / 1000); // four digits
      const bandwidth = value?.bandwidth_hz === undefined ? "–" : width(value.bandwidth_hz);
      const xDb = value?.x_db_bandwidth_hz === undefined ? "" : ` · ${spec.x_db} dB: ${width(value.x_db_bandwidth_hz)}`;
      return `${spec.percent ?? 99} %: ${bandwidth}${xDb}`;
    }
    case "snr":
      return value?.snr_db === undefined ? "–" : `${value.snr_db.toFixed(2)} dB (${level(value.signal)} over ${level(value.noise)})`;
  }
}

// The bands of a measurement on the plot: the channel, the occupied band found, or the signal and noise bands.
export function measurementBands(spec: MeasurementSpec, value: MeasurementValue | undefined, enbwHz = 0): Band[] {
  const around = (center: number | undefined, width: number | undefined, label: string): Band[] =>
    center === undefined || width === undefined ? [] : [{ startHz: center - width / 2, stopHz: center + width / 2, label }];
  switch (spec.type) {
    case "channel_power":
      return around(spec.center_hz, spec.bandwidth_hz, spec.name);
    case "obw":
      return value?.start_hz === undefined || value.stop_hz === undefined ? [] : [{ startHz: value.start_hz, stopHz: value.stop_hz, label: spec.name }];
    case "snr": {
      const signal = around(value?.signal_hz, spec.bandwidth_hz ?? enbwHz, `${spec.name} signal`);
      return [...signal, ...around(spec.noise_hz, spec.noise_bandwidth_hz ?? spec.bandwidth_hz ?? enbwHz, `${spec.name} noise`)];
    }
  }
}

// Reads the points of a limit line as people type them: "88M -60, 108M -60", a frequency and a level per point.
export function parseLimitPoints(text: string): LimitPoint[] | Error {
  const points = text
    .split(/[,;]/)
    .filter((part) => part.trim() !== "")
    .map((part) => {
      const [frequency = "", level = "", ...rest] = part.trim().split(/\s+/);
      return rest.length > 0 ? { frequency_hz: Number.NaN, level: Number.NaN } : { frequency_hz: parseNumber(frequency), level: level === "" ? Number.NaN : Number(level) };
    });
  if (points.length < 2 || points.some((point) => !Number.isFinite(point.frequency_hz) || !Number.isFinite(point.level))) {
    return new Error("a limit line is two or more points of a frequency and a level, e.g. '88M -60, 108M -60'");
  }
  return points;
}

// Writes a limit line's test.
export function describeLimit(value: LimitValue | undefined): string {
  if (value === undefined) {
    return "–";
  }
  const margin = value.margin_db === undefined ? "no point tested" : `margin ${value.margin_db.toFixed(2)} dB at ${formatFrequency(value.margin_hz ?? 0)}`;
  return `${value.pass ? "PASS" : `FAIL (${value.failed_points} points)`} · ${margin}`;
}
