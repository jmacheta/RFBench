import { numberText, formatQuantity } from "./format";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";

export interface LevelCurve {
  receiver: string;
  antenna: string;
  start_hz: number;
  stop_hz: number;
  points: number;
  flagged: number;
}

/** A file that cannot be read has its problem instead. */
export interface LevelSummary {
  name: string;
  time?: string;
  source?: string;
  curves?: LevelCurve[];
  problem?: string;
}

export interface LevelChannel {
  channel: string;
  covered: boolean;
  offset_db?: number;
  why?: string;
}

export interface LevelState {
  calibration: LevelSummary | null;
  streams: Record<string, LevelChannel[]>;
}

/** K, or why there is none. */
export interface LevelPoint {
  hz: number;
  k_db?: number;
  flags: string[];
}

/** The highest level a calibration lets into a receiver. */
export const input_limit_dbm = -20;
const damage_margin_db = 20;

const tagged = (schema: SchemaJson | null, tag: string): SchemaParameter | undefined => schema?.parameters?.find((entry) => entry.tag === tag);

const writable = (parameter: SchemaParameter | undefined): parameter is SchemaParameter => parameter !== undefined && parameter.access !== "read";

/** undefined for a device that has no level calibration */
export function tuneParameter(schema: SchemaJson | null): SchemaParameter | undefined {
  const center = tagged(schema, "iq.center");
  const sweep = tagged(schema, "spectrum.center");
  const tune = writable(sweep) ? sweep : center;
  return writable(tune) ? tune : undefined;
}

/** Not when the level is already in dBm. */
export function levelCalibratable(schema: SchemaJson | null): boolean {
  const reference = tagged(schema, "spectrum.ref_level")?.unit;
  return (
    (schema?.streams ?? []).some((stream) => stream.kind === "iq" && stream.source === undefined) &&
    tagged(schema, "iq.center") !== undefined &&
    tagged(schema, "iq.sample_rate") !== undefined &&
    tuneParameter(schema) !== undefined &&
    (reference === undefined || reference === "dBFS")
  );
}

/** In its present mode or in another. */
export function generates(schema: SchemaJson | null): boolean {
  const has = ["generator.frequency", "generator.level", "generator.output"].every((tag) => tagged(schema, tag) !== undefined);
  return has || (tagged(schema, "device.mode")?.choices ?? []).some((choice) => choice.id === "generator");
}

/** The sweep's where there is one, else every stream's. */
function channels(state: LevelState | null, stream?: string): LevelChannel[] {
  if (state === null || state.calibration === null) {
    return [];
  }
  const named = state.streams[stream ?? "trace"];
  return named ?? Object.values(state.streams).flat();
}

/** dBm − dBFS while the stream's levels are calibrated, else null. */
export function levelOffset(state: LevelState | null, stream?: string): number | null {
  const list = channels(state, stream);
  return list.length > 0 && list.every((channel) => channel.covered) ? (list[0].offset_db ?? null) : null;
}

/** Nothing without a calibration or before its first frame. */
export function levelBadge(state: LevelState | null, stream: string): "calibrated" | "outside" | null {
  const list = state?.calibration == null ? [] : (state.streams[stream] ?? []);
  return list.length === 0 ? null : list.every((channel) => channel.covered) ? "calibrated" : "outside";
}

/** The receiver choice and antenna a device is set to. */
export function levelInput(schema: SchemaJson | null, values: Record<string, JsonValue>): { receiver?: JsonValue; antenna?: JsonValue; both: boolean } {
  const select = schema === null ? undefined : tagged(schema, "iq.receiver");
  const port = schema === null ? undefined : tagged(schema, "iq.antenna");
  const receiver = select === undefined ? undefined : values[select.id];
  return {
    receiver,
    antenna: port === undefined ? undefined : values[port.id],
    both: select?.choices?.find((choice) => choice.id === receiver)?.tag_value === "both",
  };
}

/** Of the receiver and antenna in use, else of all; "" without curves. */
export function rangeText(summary: LevelSummary, { receiver, antenna }: { receiver?: JsonValue; antenna?: JsonValue }): string {
  const curves = summary.curves ?? [];
  const used = curves.filter((curve) => curve.receiver === (receiver ?? "") && curve.antenna === (antenna ?? ""));
  const list = used.length > 0 ? used : curves;
  if (list.length === 0) {
    return "";
  }
  return `${formatQuantity(Math.min(...list.map((curve) => curve.start_hz)), "Hz", 4)} – ${formatQuantity(Math.max(...list.map((curve) => curve.stop_hz)), "Hz", 4)}`;
}

export function levelLine(state: LevelState | null, schema: SchemaJson | null, values: Record<string, JsonValue>): string {
  if (state === null || state.calibration === null) {
    return "dBFS, not calibrated";
  }
  const uncovered = channels(state).find((channel) => !channel.covered);
  if (uncovered !== undefined) {
    return `dBFS: ${uncovered.why ?? "not calibrated here"}`;
  }
  const range = rangeText(state.calibration, levelInput(schema, values));
  return `dBm, calibration ${state.calibration.name}${range === "" ? "" : ` (${range})`}`;
}

/** The reference level in dBm; a write of it subtracts the offset again. */
export function levelView(
  schema: SchemaJson,
  values: Record<string, JsonValue>,
  offset: number | null,
): { schema: SchemaJson; values: Record<string, JsonValue> } {
  const reference = tagged(schema, "spectrum.ref_level");
  if (offset === null || reference === undefined || reference.unit !== "dBFS") {
    return { schema, values };
  }
  const moved = (value: number): number => Math.round((value + offset) * 100) / 100;
  const shown: SchemaParameter = {
    ...reference,
    unit: "dBm",
    ...(reference.ranges === undefined ? {} : { ranges: reference.ranges.map((range) => ({ ...range, min: moved(range.min), max: moved(range.max) })) }),
    ...(reference.allowed === undefined ? {} : { allowed: reference.allowed.map(moved) }),
    ...(typeof reference.default_value === "number" ? { default_value: moved(reference.default_value) } : {}),
  };
  const value = values[reference.id];
  return {
    schema: { ...schema, parameters: schema.parameters!.map((entry) => (entry === reference ? shown : entry)) },
    values: typeof value === "number" ? { ...values, [reference.id]: moved(value) } : values,
  };
}

/** -20 dBm, or less on an input that stands less. */
export function inputLimit(maxInput: JsonValue | undefined): number {
  return typeof maxInput === "number" ? Math.min(input_limit_dbm, maxInput - damage_margin_db) : input_limit_dbm;
}

/** From 1 MHz; a side that does not say does not narrow. */
export function sharedRange(tune: SchemaParameter | undefined, source: SchemaParameter | undefined): { start: number; stop: number } | null {
  let start = 1e6;
  let stop = Infinity;
  for (const parameter of [tune, source]) {
    const ranges = parameter?.ranges ?? [];
    if (ranges.length > 0) {
      start = Math.max(start, Math.min(...ranges.map((range) => range.min)));
      stop = Math.min(stop, Math.max(...ranges.map((range) => range.max)));
    }
  }
  return start < stop && Number.isFinite(stop) ? { start, stop } : null;
}

const skip_words: Record<string, string> = {
  weak: "the tone was too weak at this input",
  clipped: "the input clipped",
  frequency: "the generator does not reach it",
  nonlinear: "no level step read right (compression or a spur)",
};

export function flaggedLines(points: LevelPoint[], skipped: { hz: number; why: string; element?: string }[] = []): string[] {
  const reasons = new Map<string, number[]>();
  const add = (why: string, hz: number): void => {
    const list = reasons.get(why) ?? [];
    if (!list.includes(hz)) {
      reasons.set(why, [...list, hz]);
    }
  };
  for (const entry of skipped) {
    add(entry.element === undefined ? entry.why : `${entry.why} gain step`, entry.hz);
  }
  for (const point of points) {
    if (point.k_db !== undefined) {
      point.flags.forEach((flag) => add(flag, point.hz));
    }
  }
  return [...reasons].map(([why, list]) => {
    const step = why.endsWith(" gain step");
    const reason = skip_words[step ? why.slice(0, -" gain step".length) : why] ?? why;
    const sorted = [...list].sort((a, b) => a - b);
    const at = sorted.length > 6 ? `${sorted.length} frequencies from ${formatQuantity(sorted[0], "Hz", 3)} to ${formatQuantity(sorted.at(-1)!, "Hz", 3)}` : sorted.map((hz) => formatQuantity(hz, "Hz", 3)).join(", ");
    return `${step ? "Some gains not measured" : "Not used"} at ${at}: ${reason}.`;
  });
}

/** "" while the progress says too little */
export function timeLeft(fraction: number | null, elapsed_s: number): string {
  if (fraction === null || fraction < 0.05 || elapsed_s <= 0) {
    return "";
  }
  const left = (elapsed_s * (1 - fraction)) / fraction;
  return left < 90 ? `about ${numberText(Math.max(1, Math.round(left)))} s left` : `about ${numberText(Math.round(left / 60))} min left`;
}
