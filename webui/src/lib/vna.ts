/**
 * The network analyzer views: which streams carry S-parameters (from the `vna.parameters` tag), the formats of a
 * complex reflection or transmission coefficient and the Smith chart geometry. Pure functions, no Svelte, no canvas;
 * complex data is re and im back to back, as `DecodedChannel` holds it.
 */

import { measureOfFrame, type ChannelArrays, type PointFormats, type Readout, type TimeDomainReadout } from "./measure";
import type { JsonValue, SchemaJson, SchemaStream } from "./panel";
import type { DecodedFrame } from "./protocol";
import type { DrawnMemory } from "./traces";

/** The reference impedance the Smith chart and the impedance readout are normalised to. */
export const z0_ohm = 50;

/**
 * The S-parameter channel ids a schema names: the `tag_value`s of the choices of its `vna.parameters` parameter.
 *
 * @param schema the device schema
 *
 * @return the channel ids, empty for a schema without the tag
 */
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

/**
 * Whether a stream carries S-parameters: a trace stream whose channels are all named by the schema's `vna.parameters`.
 *
 * @param schema the device schema
 * @param stream the stream
 *
 * @return true for an S-parameter stream
 */
export function isSParameterStream(schema: SchemaJson, stream: SchemaStream): boolean {
  const channels = stream.channels ?? [];
  const named = sParameterChannels(schema);
  return (stream.kind ?? "trace") === "trace" && channels.length > 0 && channels.every((id) => named.has(id));
}

/** Whether a channel id is a transmission (`s21`, `s12`) rather than a reflection (`s11`, `s22`). */
export function isTransmission(id: string): boolean {
  return /^s\d\d$/.test(id) && id[1] !== id[2];
}

/** The value of a tile's `channel` setting that shows every channel of the stream. */
export const all_channels = "all";

/**
 * The channels a tile shows: its `channel` setting when the stream has it (or `all` where the view allows it), else the
 * first transmission for a transmission view, else the first reflection, else the first channel.
 *
 * @param settings the tile's settings
 * @param channels the stream's channels
 * @param transmission whether the view is about transmission (mag + phase, group delay)
 * @param allowAll whether the view draws several channels at once
 *
 * @return the channel ids to draw, in stream order
 */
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

/**
 * The rule the time domain's boxes follow: the unit they are typed in and the distance rule that converts it. The unit
 * is metres when the tile's Time domain view shows distance, else seconds; the rule is the reflection's round trip or
 * the transmission's one-way delay from the shown channel's kind.
 *
 * @param timeDistance whether the tile's time view shows distance
 * @param channel the shown channel's id
 *
 * @return the unit and the rule
 */
export function timeBoxRule(timeDistance: boolean, channel: string): { unit: "s" | "m"; reflection: boolean } {
  return { unit: timeDistance ? "m" : "s", reflection: !isTransmission(channel) };
}

/**
 * The magnitude in dB of each point, 20·log10|S|.
 *
 * @param values re and im back to back
 *
 * @return one value per point
 */
export function magnitudeDb(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const re = values[2 * index];
    const im = values[2 * index + 1];
    out[index] = 10 * Math.log10(re * re + im * im);
  }
  return out;
}

/**
 * The phase in degrees of each point, wrapped to −180 … 180.
 *
 * @param values re and im back to back
 *
 * @return one value per point
 */
export function phaseDeg(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    out[index] = (Math.atan2(values[2 * index + 1], values[2 * index]) * 180) / Math.PI;
  }
  return out;
}

/**
 * Unwraps a phase: every step between neighbours larger than 180° is taken as the short way round, so the result is
 * continuous and starts at the first value.
 *
 * @param phase the wrapped phase in degrees
 *
 * @return the unwrapped phase in degrees
 */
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

/**
 * The group delay −dφ/dω from the unwrapped phase, as the slope over an aperture of `aperture` points either side
 * (fewer at the ends).
 *
 * @param unwrapped the unwrapped phase in degrees
 * @param frequencyHz the frequency of each point
 * @param aperture the points taken either side of each point
 *
 * @return the delay in seconds, one per point; NaN where the aperture holds no frequency step
 */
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

/**
 * The VSWR of each point, (1 + |Γ|) / (1 − |Γ|); Infinity where |Γ| ≥ 1.
 *
 * @param values re and im back to back
 *
 * @return one value per point
 */
export function vswr(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const magnitude = Math.hypot(values[2 * index], values[2 * index + 1]);
    out[index] = magnitude >= 1 ? Infinity : (1 + magnitude) / (1 - magnitude);
  }
  return out;
}

/**
 * The return loss of each point, −20·log10|S| in dB — the magnitude in dB with its sign flipped.
 *
 * @param values re and im back to back
 *
 * @return one value per point
 */
export function returnLossDb(values: ArrayLike<number>): Float64Array {
  const out = new Float64Array(values.length / 2);
  for (let index = 0; index < out.length; ++index) {
    const re = values[2 * index];
    const im = values[2 * index + 1];
    out[index] = -10 * Math.log10(re * re + im * im);
  }
  return out;
}

/**
 * The impedance a reflection coefficient means, Z = Z0·(1 + Γ) / (1 − Γ).
 *
 * @param re the real part of Γ
 * @param im the imaginary part of Γ
 * @param z0 the reference impedance
 *
 * @return resistance and reactance in Ω; Infinity for Γ = 1
 */
export function impedance(re: number, im: number, z0 = z0_ohm): { r: number; x: number } {
  const denominator = (1 - re) * (1 - re) + im * im;
  if (denominator === 0) {
    return { r: Infinity, x: Infinity };
  }
  // (1 + Γ)(1 − Γ*) / |1 − Γ|²
  return { r: (z0 * (1 - re * re - im * im)) / denominator, x: (z0 * 2 * im) / denominator };
}

/**
 * The reflection coefficient of a normalised impedance, Γ = (z − 1) / (z + 1); the inverse of `impedance`.
 *
 * @param r the normalised resistance
 * @param x the normalised reactance
 *
 * @return Γ
 */
export function gammaOf(r: number, x: number): { re: number; im: number } {
  const denominator = (r + 1) * (r + 1) + x * x;
  return { re: (r * r + x * x - 1) / denominator, im: (2 * x) / denominator };
}

/** The circle of constant normalised resistance r on the Γ plane: centre (r / (1 + r), 0), radius 1 / (1 + r). */
export function resistanceCircle(r: number): { cx: number; cy: number; radius: number } {
  return { cx: r / (1 + r), cy: 0, radius: 1 / (1 + r) };
}

/** The circle of constant normalised reactance x on the Γ plane: centre (1, 1 / x), radius 1 / |x|; drawn inside |Γ| ≤ 1. */
export function reactanceCircle(x: number): { cx: number; cy: number; radius: number } {
  return { cx: 1, cy: 1 / x, radius: 1 / Math.abs(x) };
}

/** The impedance every S-parameter refers to, in Ω. */
export const reference_impedance = 50;

/** The normalised values the Smith chart's grid draws, as resistance circles and ± reactance arcs. */
export const smith_grid = [0.2, 0.5, 1, 2, 5];

/**
 * The point of a complex trace nearest to a point of the Γ plane, for the cursor readout.
 *
 * @param values re and im back to back
 * @param re the real part of the point
 * @param im the imaginary part of the point
 *
 * @return the index of the nearest point, −1 for an empty trace
 */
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

/**
 * A y range for a format that is stable from frame to frame: the finite values rounded out to whole `step`s.
 *
 * @param series the values of every drawn channel
 * @param step the rounding step
 *
 * @return the range, null when no value is finite
 */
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

/**
 * The group delay range of the points within `windowDb` of the channel's largest magnitude, where the phase is above
 * the noise; outside the pass band of a filter the delay of noise would swamp the axis.
 *
 * @param delays the delay of each point
 * @param magnitudes the magnitude in dB of each point
 * @param windowDb how far below the peak a point still counts
 *
 * @return the range, null when no point counts
 */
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

/**
 * The x grid of the time domain view: the server's time grid in s, or — when the view shows distance — the server's
 * distance grid in m of the drawn channel's kind, the reflection grid for S11/S22 and the transmission grid for
 * S21/S12. The browser computes no transform of its own.
 *
 * @param readout the frame's time domain result
 * @param id the channel the tile draws
 * @param distance whether the view shows metres
 *
 * @return the grid's values as the server wrote them, `"nan"` for a non-finite one
 */
export function timeAxis(readout: TimeDomainReadout, id: string, distance: boolean): (number | string)[] {
  if (!distance) {
    return readout.time;
  }
  return readout.distance[isTransmission(id) ? "transmission" : "reflection"] ?? readout.time;
}

/**
 * The y values of the time domain view: the server's response of one channel, linear, or in dB re full reflection for a
 * band-pass. A non-finite point reads NaN, and a dB of a non-positive response reads −∞, so neither reaches the plot as
 * a number.
 *
 * @param readout the frame's time domain result
 * @param index the frame channel
 * @param db whether the response is in dB
 *
 * @return the values, one per point of the time grid
 */
export function timeResponse(readout: TimeDomainReadout, index: number, db: boolean): Float64Array {
  return Float64Array.from(readout.channels[index] ?? [], (value) => {
    if (typeof value !== "number" || !Number.isFinite(value)) {
      return Number.NaN;
    }
    return db ? (value > 0 ? 20 * Math.log10(value) : Number.NEGATIVE_INFINITY) : value;
  });
}

/** The cartesian S-parameter formats a view draws: the view id without its `vna_` prefix. */
export type Format = "logmag" | "phase" | "magphase" | "vswr" | "returnloss" | "delay" | "time";

/** One drawn line: its name and label, the uPlot scale it is drawn on, its unit and its values; a memory line is dashed. */
export interface Line {
  trace: number;
  name: string; // the trace's name (S11), what an export heads its column with
  label: string; // the plot's legend text
  scale: "y" | "y2";
  unit: string;
  values: Float64Array;
  color: number; // the trace colour
  dashed?: boolean;
}

/**
 * The lines of a format: one per trace, or for magnitude with phase the magnitude and the phase. The
 * unwrapped phase and the group delay take the frame's server values when it carries them; a frame without them
 * (a memory, an unprocessed frame) falls back to the browser's own unwrap and ±2-point slope. The VNA views draw them
 * and the CSV export heads its columns with their name and unit.
 *
 * @param current the frame
 * @param hz the frame's x values in Hz
 * @param shownFormat the format
 * @param traces the traces to draw, each with its name and frame channel
 * @param unwrapped whether the phase is unwrapped
 * @param delays the header's group delay of each channel, in seconds, or null
 * @param unwraps the header's unwrapped phase of each channel, in °, or null
 *
 * @return the lines
 */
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

/** The dashed lines of one memory in a format. */
export function memoryLines(memory: DrawnMemory, hz: number[], shownFormat: Format, unwrapped: boolean): Line[] {
  const header = measureOfFrame(memory.frame);
  return buildLines(memory.frame, hz, shownFormat, [{ id: memory.id, name: memory.name, index: 0 }], unwrapped, header?.delay ?? null, header?.unwrap ?? null).map((line) => ({ ...line, dashed: true }));
}

/** One S-parameter of a sweep as a marker is read on it: its values as re and im back to back, and its group delay. */
export interface MarkerTrace {
  xs: ArrayLike<number>;
  values: ArrayLike<number>;
  delay?: ArrayLike<number | string> | null;
}

/**
 * The display formats of one complex point, the server's names.
 *
 * @param re the real part
 * @param im the imaginary part
 * @param delay the group delay in s, NaN for none
 *
 * @return the formats
 */
function pointFormats(re: number, im: number, delay: number): PointFormats {
  const mag = Math.hypot(re, im);
  const z = impedance(re, im);
  const square = z.r * z.r + z.x * z.x;
  const [g, b] = [z.r / square, -z.x / square];
  const phase = (Math.atan2(im, re) * 180) / Math.PI;
  return { logmag: 20 * Math.log10(mag), mag, phase, unwrap: phase, re, im, swr: mag < 1 ? (1 + mag) / (1 - mag) : Infinity, rl: -20 * Math.log10(mag), z_r: z.r, z_x: z.x, z_mag: Math.hypot(z.r, z.x), g, b, y_mag: Math.hypot(g, b), delay };
}

/**
 * The markers as a tile of one S-parameter shows them: each at its frequency on the tile's S-parameter, so a marker the
 * server evaluated on another one is read again, and its delta against its reference's reading on the same one.
 *
 * @param readouts the server's readouts
 * @param channel the tile's S-parameter
 * @param referenceOf the marker a marker is a delta to
 * @param traceOf the tile's S-parameter in the data a readout reads: the live sweep or its memory; null when it has none
 *
 * @return the readouts
 */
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
    const read: Readout = { ...rest, channel, y: { re: point.re, im: point.im }, formats: pointFormats(point.re, point.im, typeof delay === "number" ? delay : NaN) };
    const reference = readouts.find((candidate) => candidate.id === referenceOf(readout.id));
    const base = reference?.x === undefined || !reference.found ? null : at(trace, reference.x);
    if (reference?.x !== undefined && base !== null) {
      read.dx = readout.x - reference.x;
      read.dy = 20 * Math.log10(Math.hypot(point.re, point.im) / Math.hypot(base.re, base.im));
    }
    return read;
  });
}
