/**
 * The level calibration of a receiver that reads dB relative to full scale, as the screen shows it: whether a schema has
 * one, what the state says, the reference level in the shown unit, the input level of a connection and the words of a
 * result. Pure functions, no Svelte.
 */

import { commaNumber, commaQuantity } from "./format";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";

/** One curve of a calibration as the server lists it. */
export interface LevelCurve {
  receiver: string;
  antenna: string;
  start_hz: number;
  stop_hz: number;
  points: number;
  flagged: number;
}

/** A stored calibration; a file that cannot be read has its problem instead. */
export interface LevelSummary {
  name: string;
  time?: string;
  source?: string;
  curves?: LevelCurve[];
  problem?: string;
}

/** Whether one channel of a stream reads dBm, and why not. */
export interface LevelChannel {
  channel: string;
  covered: boolean;
  offset_db?: number;
  why?: string;
}

/** What the `calibration.level` event says of a device. */
export interface LevelState {
  calibration: LevelSummary | null;
  streams: Record<string, LevelChannel[]>;
}

/** One point of a run: K, or why there is none. */
export interface LevelPoint {
  hz: number;
  k_db?: number;
  flags: string[];
}

/** The highest level into a receiver a calibration uses, and how far below its damage level. */
export const input_limit_dbm = -20;
const damage_margin_db = 20;

const tagged = (schema: SchemaJson | null, tag: string): SchemaParameter | undefined => schema?.parameters?.find((entry) => entry.tag === tag);

const writable = (parameter: SchemaParameter | undefined): parameter is SchemaParameter => parameter !== undefined && parameter.access !== "read";

/** The parameter a receiver is tuned with, undefined for a device that has no level calibration. */
export function tuneParameter(schema: SchemaJson | null): SchemaParameter | undefined {
  const center = tagged(schema, "iq.center");
  const sweep = tagged(schema, "spectrum.center");
  const tune = writable(sweep) ? sweep : center;
  return writable(tune) ? tune : undefined;
}

/**
 * Whether a device's levels can be calibrated: an IQ stream with a center it can tune, a sample rate, and a level that
 * is not already in dBm.
 */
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

/** Whether an open device can be the calibration's generator, in its present mode or in another. */
export function generates(schema: SchemaJson | null): boolean {
  const has = ["generator.frequency", "generator.level", "generator.output"].every((tag) => tagged(schema, tag) !== undefined);
  return has || (tagged(schema, "device.mode")?.choices ?? []).some((choice) => choice.id === "generator");
}

/** The channels the screen speaks of: the sweep's where there is one, else every stream's. */
function channels(state: LevelState | null, stream?: string): LevelChannel[] {
  if (state === null || state.calibration === null) {
    return [];
  }
  const named = state.streams[stream ?? "trace"];
  return named ?? Object.values(state.streams).flat();
}

/** dBm − dBFS while the shown levels of a stream are calibrated, else null. */
export function levelOffset(state: LevelState | null, stream?: string): number | null {
  const list = channels(state, stream);
  return list.length > 0 && list.every((channel) => channel.covered) ? (list[0].offset_db ?? null) : null;
}

/** The badge of a tile: nothing without a calibration or before its first frame. */
export function levelBadge(state: LevelState | null, stream: string): "calibrated" | "outside" | null {
  const list = state?.calibration == null ? [] : (state.streams[stream] ?? []);
  return list.length === 0 ? null : list.every((channel) => channel.covered) ? "calibrated" : "outside";
}

/** The range of the curves of the receiver and antenna in use, else of all, as words; "" without curves. */
export function rangeText(summary: LevelSummary, receiver?: JsonValue, antenna?: JsonValue): string {
  const curves = summary.curves ?? [];
  const used = curves.filter((curve) => curve.receiver === (receiver ?? "") && curve.antenna === (antenna ?? ""));
  const list = used.length > 0 ? used : curves;
  if (list.length === 0) {
    return "";
  }
  return `${commaQuantity(Math.min(...list.map((curve) => curve.start_hz)), "Hz", 4)} – ${commaQuantity(Math.max(...list.map((curve) => curve.stop_hz)), "Hz", 4)}`;
}

/** The line of the Amplitude section: the unit the levels are in, and why. */
export function levelLine(state: LevelState | null, values: Record<string, JsonValue>): string {
  if (state === null || state.calibration === null) {
    return "dBFS, not calibrated";
  }
  const uncovered = channels(state).find((channel) => !channel.covered);
  if (uncovered !== undefined) {
    return `dBFS: ${commaNumbers(uncovered.why ?? "not calibrated here")}`;
  }
  const range = rangeText(state.calibration, values.receiver, values.antenna);
  return `dBm, calibration ${state.calibration.name}${range === "" ? "" : ` (${range})`}`;
}

/** A server text with decimal commas in its numbers. */
function commaNumbers(text: string): string {
  return text.replace(/(\d)\.(?=\d)/g, "$1,");
}

/**
 * The schema and values as the screen shows a calibrated receiver: the reference level in dBm, everything else as it is.
 * A write of it subtracts the offset again.
 */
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

/** The highest level a calibration lets into the receiver: -20 dBm, or less on an input that stands less. */
export function inputLimit(maxInput: JsonValue | undefined): number {
  return typeof maxInput === "number" ? Math.min(input_limit_dbm, maxInput - damage_margin_db) : input_limit_dbm;
}

/** The frequencies both a receiver and a generator tune, from 1 MHz; a side that does not say does not narrow. */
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

/** The flagged and skipped points of a finished run in words, one line per reason. */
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
    const at = sorted.length > 6 ? `${sorted.length} frequencies from ${commaQuantity(sorted[0], "Hz", 3)} to ${commaQuantity(sorted.at(-1)!, "Hz", 3)}` : sorted.map((hz) => commaQuantity(hz, "Hz", 3)).join(", ");
    return `${step ? "Some gains not measured" : "Not used"} at ${at}: ${reason}.`;
  });
}

/** The time a run has left from how far it came, "" while that says too little. */
export function timeLeft(fraction: number | null, elapsed_s: number): string {
  if (fraction === null || fraction < 0.05 || elapsed_s <= 0) {
    return "";
  }
  const left = (elapsed_s * (1 - fraction)) / fraction;
  return left < 90 ? `about ${commaNumber(Math.max(1, Math.round(left)))} s left` : `about ${commaNumber(Math.round(left / 60))} min left`;
}
