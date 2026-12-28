/** Complex data is re and im back to back, as `DecodedChannel` holds it. */

import { measureOfFrame, type ChannelArrays, type PointFormats, type Readout, type TimeDomainReadout } from "./measure";
import type { JsonValue, SchemaJson, SchemaStream } from "./panel";
import type { DecodedFrame } from "./protocol";
import type { DrawnMemory } from "./traces";

export const z0_ohm = 50;

export function sParameterChannels(schema: SchemaJson): Set<string> {
  const ids = new Set<string>();
  for (const parameter of schema.parameters ?? []) {
    if (parameter.tag === "vna.parameters") {
      for (const choice of parameter.choices ?? []) {
        for (const id of (choice.tag_value ?? "").split(",")) {
          if (id.trim() !== "") {
            ids.add(id.trim());
          }
        }
      }
    }
  }
  return ids;
}

/** All of its channels are named by the schema's `vna.parameters`. */
export function isSParameterStream(schema: SchemaJson, stream: SchemaStream): boolean {
  const channels = stream.channels ?? [];
  const named = sParameterChannels(schema);
  return (stream.kind ?? "trace") === "trace" && channels.length > 0 && channels.every((id) => named.has(id));
}

export function isTransmission(id: string): boolean {
  return /^s\d\d$/.test(id) && id[1] !== id[2];
}

export const all_channels = "all";

/** The `channel` setting when the stream has it, else the first transmission or reflection, else the first channel. */
export function shownChannels(settings: Record<string, JsonValue>, channels: string[], transmission: boolean, allowAll: boolean): string[] {
  const wanted = settings.channel;
  if (allowAll && wanted === all_channels) {
    return [...channels];
  }
  if (typeof wanted === "string" && channels.includes(wanted)) {
    return [wanted];
  }
  const fallback = channels.find((id) => isTransmission(id) === transmission) ?? channels[0];
  return fallback === undefined ? [] : [fallback];
}

/** What the format means something for: an impedance and a match are read from a reflection only. */
export function viewFits(view: string, channel: string): boolean {
  const reflection = view === "vna_smith" || view === "vna_vswr" || view === "vna_returnloss";
  const single = reflection || view === "vna_magphase" || view === "vna_polar";
  return channel === all_channels ? !single && view !== "vna_trend" : !(reflection && isTransmission(channel));
}

/** The `channel` setting, else what the view is made for. */
export function tileChannels(view: string, settings: Record<string, JsonValue>, channels: string[]): string[] {
  return shownChannels(settings, channels, view === "vna_magphase" || view === "vna_delay", viewFits(view, all_channels));
}

/** A reflection's distance is its round trip, a transmission's its one way. */
export function timeBoxRule(timeDistance: boolean, channel: string): { unit: "s" | "m"; reflection: boolean } {
  return { unit: timeDistance ? "m" : "s", reflection: !isTransmission(channel) };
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

/** −180 … 180° */
export function phaseDeg(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    out[index] = (Math.atan2(values[2 * index + 1], values[2 * index]) * 180) / Math.PI;
  }
  return out;
}

/** A step larger than 180° is taken the short way round. */
export function unwrapDeg(phase: ArrayLike<number>): Float64Array {
  const out = new Float64Array(phase.length);
  let offset = 0;
  for (let index = 0; index < phase.length; ++index) {
    if (index > 0) {
      const step = phase[index] - phase[index - 1];
      offset -= 360 * Math.round(step / 360);
    }
    out[index] = phase[index] + offset;
  }
  return out;
}

/** −dφ/dω over `aperture` points either side, fewer at the ends; NaN where these hold no frequency step. */
export function groupDelay(unwrapped: ArrayLike<number>, frequencyHz: ArrayLike<number>, aperture = 2): Float64Array {
  const count = unwrapped.length;
  const out = new Float64Array(count);
  for (let index = 0; index < count; ++index) {
    const low = Math.max(0, index - aperture);
    const high = Math.min(count - 1, index + aperture);
    const df = frequencyHz[high] - frequencyHz[low];
    out[index] = df === 0 ? NaN : -(unwrapped[high] - unwrapped[low]) / (360 * df);
  }
  return out;
}

/** Infinity where |Γ| ≥ 1 */
export function vswr(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const magnitude = Math.hypot(values[2 * index], values[2 * index + 1]);
    out[index] = magnitude >= 1 ? Infinity : (1 + magnitude) / (1 - magnitude);
  }
  return out;
}

export function returnLossDb(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const re = values[2 * index];
    const im = values[2 * index + 1];
    out[index] = -10 * Math.log10(re * re + im * im);
  }
  return out;
}

/** Ω; Infinity for Γ = 1 */
export function impedance(re: number, im: number, z0 = z0_ohm): { r: number; x: number } {
  const denominator = (1 - re) * (1 - re) + im * im;
  if (denominator === 0) {
    return { r: Infinity, x: Infinity };
  }
  // (1 + Γ)(1 − Γ*) / |1 − Γ|²
  return { r: (z0 * (1 - re * re - im * im)) / denominator, x: (z0 * 2 * im) / denominator };
}

/** The inverse of `impedance`, normalised. */
export function gammaOf(r: number, x: number): { re: number; im: number } {
  const denominator = (r + 1) * (r + 1) + x * x;
  return { re: (r * r + x * x - 1) / denominator, im: (2 * x) / denominator };
}

/** On the Γ plane: centre (r / (1 + r), 0), radius 1 / (1 + r). */
export function resistanceCircle(r: number): { cx: number; cy: number; radius: number } {
  return { cx: r / (1 + r), cy: 0, radius: 1 / (1 + r) };
}

/** On the Γ plane: centre (1, 1 / x), radius 1 / |x|. */
export function reactanceCircle(x: number): { cx: number; cy: number; radius: number } {
  return { cx: 1, cy: 1 / x, radius: 1 / Math.abs(x) };
}

/** Ω; what the server normalised the frame to. */
export function referenceOhm(header: { provenance?: Record<string, unknown> } | undefined): number {
  const ohm = header?.provenance?.reference_ohm;
  return typeof ohm === "number" ? ohm : z0_ohm;
}

export const smith_grid = [0.2, 0.5, 1, 2, 5];

/** −1 for an empty trace */
export function nearestPoint(values: ArrayLike<number>, re: number, im: number): number {
  let best = -1;
  let bestDistance = Infinity;
  for (let index = 0; index < values.length / 2; ++index) {
    const distance = (values[2 * index] - re) ** 2 + (values[2 * index + 1] - im) ** 2;
    if (distance < bestDistance) {
      best = index;
      bestDistance = distance;
    }
  }
  return best;
}

/** Whole `step`s, so the axis is stable from frame to frame; null when no value is finite. */
export function roundedRange(series: ArrayLike<number>[], step: number): { min: number; max: number } | null {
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
  if (!Number.isFinite(min)) {
    return null;
  }
  const low = Math.floor(min / step) * step;
  const high = Math.ceil(max / step) * step;
  return { min: low || 0, max: high === low ? low + step : high || 0 };
}

/** Only points within `windowDb` of the peak: outside a filter's pass band the delay of noise would swamp the axis. */
export function delayRange(delays: ArrayLike<number>, magnitudes: ArrayLike<number>, windowDb = 30): { min: number; max: number } | null {
  let peak = -Infinity;
  for (let index = 0; index < magnitudes.length; ++index) {
    peak = Math.max(peak, magnitudes[index]);
  }
  const kept: number[] = [];
  for (let index = 0; index < delays.length; ++index) {
    if (magnitudes[index] >= peak - windowDb && Number.isFinite(delays[index])) {
      kept.push(delays[index]);
    }
  }
  if (kept.length === 0) {
    return null;
  }
  // The outermost 2 % of the points are left out, so single spikes of a noisy phase do not set the axis.
  kept.sort((a, b) => a - b);
  const trim = Math.floor(kept.length * 0.02);
  const min = Math.min(0, kept[trim]);
  const max = kept[kept.length - 1 - trim];
  const margin = (max - min) * 0.1 || 1;
  return { min, max: max + margin };
}

/** The server's grid in s, or in m by the channel's kind. */
export function timeAxis(readout: TimeDomainReadout, id: string, distance: boolean): (number | string)[] {
  if (!distance) {
    return readout.time;
  }
  return readout.distance[isTransmission(id) ? "transmission" : "reflection"] ?? readout.time;
}

/** A non-finite point reads NaN, and a dB of a non-positive response −∞. */
export function timeResponse(readout: TimeDomainReadout, index: number, db: boolean): Float64Array {
  return Float64Array.from(readout.channels[index] ?? [], (value) => {
    if (typeof value !== "number" || !Number.isFinite(value)) {
      return Number.NaN;
    }
    return db ? (value > 0 ? 20 * Math.log10(value) : Number.NEGATIVE_INFINITY) : value;
  });
}

/** The view id without its `vna_` prefix. */
export type Format = "logmag" | "phase" | "magphase" | "vswr" | "returnloss" | "delay" | "time";

export interface Line {
  trace: number;
  name: string; // the trace's name (S11), what an export heads its column with
  label: string;
  scale: "y" | "y2";
  unit: string;
  values: Float64Array;
  color: number;
  memory?: DrawnMemory;
}

/** The server's unwrapped phase and group delay where the frame carries them, else the browser's own with a ±2-point slope. */
export function buildLines(
  current: DecodedFrame,
  hz: number[],
  shownFormat: Format,
  traces: { id: number; name: string; index: number }[],
  unwrapped: boolean,
  delays: ChannelArrays | null,
  unwraps: ChannelArrays | null,
): Line[] {
  const result: Line[] = [];
  for (const { id: trace, name, index } of traces) {
    const channel = current.channels[index];
    if (channel === undefined || !channel.complex) {
      continue;
    }
    const wrapped = shownFormat === "phase" || shownFormat === "magphase" || shownFormat === "delay" ? phaseDeg(channel.values) : null;
    const browserPhase = wrapped === null ? null : unwrapped || shownFormat === "delay" ? unwrapDeg(wrapped) : wrapped;
    // An unwrapping tile draws the server's unwrapped phase when the frame carries one.
    const headerUnwrap = unwraps?.[index];
    const phase =
      unwrapped && headerUnwrap !== undefined && headerUnwrap !== null
        ? Float64Array.from(headerUnwrap, (value) => (typeof value === "number" ? value : Number.NaN))
        : browserPhase;
    if (shownFormat === "logmag" || shownFormat === "magphase") {
      result.push({ trace, color: trace, name, label: shownFormat === "magphase" ? `${name} mag` : name, scale: "y", unit: "dB", values: magnitudeDb(channel.values) });
    }
    if ((shownFormat === "phase" || shownFormat === "magphase") && phase !== null) {
      result.push({ trace, color: shownFormat === "magphase" ? ((trace + 5) % 12) + 1 : trace, name, label: shownFormat === "magphase" ? `${name} phase` : name, scale: shownFormat === "magphase" ? "y2" : "y", unit: "°", values: phase });
    }
    if (shownFormat === "vswr") {
      result.push({ trace, color: trace, name, label: name, scale: "y", unit: "", values: vswr(channel.values) });
    }
    if (shownFormat === "returnloss") {
      result.push({ trace, color: trace, name, label: name, scale: "y", unit: "dB", values: returnLossDb(channel.values) });
    }
    if (shownFormat === "delay" && browserPhase !== null) {
      const server = delays?.[index];
      const values =
        server === undefined || server === null
          ? Float64Array.from(groupDelay(browserPhase, hz), (seconds) => seconds * 1e9)
          : Float64Array.from(server, (value) => (typeof value === "number" ? value * 1e9 : Number.NaN));
      result.push({ trace, color: trace, name, label: name, scale: "y", unit: "ns", values });
    }
  }
  return result;
}

export function memoryLines(memory: DrawnMemory, hz: number[], shownFormat: Format, unwrapped: boolean): Line[] {
  const header = measureOfFrame(memory.frame);
  return buildLines(memory.frame, hz, shownFormat, [{ id: memory.id, name: memory.name, index: 0 }], unwrapped, header?.delay ?? null, header?.unwrap ?? null).map((line) => ({ ...line, memory }));
}

/** re and im back to back */
export interface MarkerTrace {
  xs: ArrayLike<number>;
  values: ArrayLike<number>;
  delay?: ArrayLike<number | string> | null;
  z0?: number; // Ω
}

/** Under the server's names; `delay` in s, NaN for none. */
function pointFormats(re: number, im: number, delay: number, z0?: number): PointFormats {
  const mag = Math.hypot(re, im);
  const z = impedance(re, im, z0);
  const square = z.r * z.r + z.x * z.x;
  const [g, b] = [z.r / square, -z.x / square];
  const phase = (Math.atan2(im, re) * 180) / Math.PI;
  return { logmag: 20 * Math.log10(mag), mag, phase, unwrap: phase, re, im, swr: mag < 1 ? (1 + mag) / (1 - mag) : Infinity, rl: -20 * Math.log10(mag), z_r: z.r, z_x: z.x, z_mag: Math.hypot(z.r, z.x), g, b, y_mag: Math.hypot(g, b), delay };
}

/** A marker the server evaluated on another S-parameter is read again on this one, and so is its delta's reference. */
export function markersOnChannel(readouts: Readout[], channel: string, referenceOf: (id: string) => string | undefined, traceOf: (readout: Readout) => MarkerTrace | null): Readout[] {
  const at = (trace: MarkerTrace, x: number): { re: number; im: number; index: number } | null => {
    let index = -1;
    for (let point = 0; point < trace.xs.length; ++point) {
      if (index < 0 || Math.abs(trace.xs[point] - x) < Math.abs(trace.xs[index] - x)) {
        index = point;
      }
    }
    return index < 0 ? null : { re: trace.values[2 * index], im: trace.values[2 * index + 1], index };
  };
  return readouts.map((readout) => {
    if (readout.channel === channel || !readout.found || readout.x === undefined) {
      return readout;
    }
    // what only the marker's own S-parameter has: its crossings and noise density
    const { left: _left, right: _right, bandwidth: _bandwidth, noise: _noise, dx: _dx, dy: _dy, formats: _formats, ...rest } = readout;
    const trace = traceOf(readout);
    const point = trace === null ? null : at(trace, readout.x);
    if (trace === null || point === null) {
      return { ...rest, channel, found: false, warnings: [`no ${channel.toUpperCase()}`] };
    }
    const delay = trace.delay?.[point.index];
    const read: Readout = { ...rest, channel, y: { re: point.re, im: point.im }, formats: pointFormats(point.re, point.im, typeof delay === "number" ? delay : NaN, trace.z0) };
    const reference = readouts.find((candidate) => candidate.id === referenceOf(readout.id));
    const base = reference?.x === undefined || !reference.found ? null : at(trace, reference.x);
    if (reference?.x !== undefined && base !== null) {
      read.dx = readout.x - reference.x;
      read.dy = 20 * Math.log10(Math.hypot(point.re, point.im) / Math.hypot(base.re, base.im));
    }
    return read;
  });
}
