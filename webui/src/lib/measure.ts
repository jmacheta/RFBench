import { applies, type DataKind } from "./data_kind";
import type { LimitState } from "./plot";
import { measurementsFor, type Measurement, type MeasurementMethod, type MeasurementSetting } from "./measurement";
import type { JsonValue, SchemaJson } from "./panel";
import { decodeFrame, type Axis, type DecodedFrame } from "./protocol";

export type TraceMode = "clear_write" | "average" | "max_hold" | "min_hold" | "view" | "blank";

export type MarkerKind = "x" | "peak" | "min" | "next_peak" | "peak_left" | "peak_right" | "ndb" | "noise";

export interface TraceSetting {
  id: number; // 1–12
  source: string;
  mode: TraceMode;
  count?: number; // the average count, 2–10000, used by `average`
  math?: string; // "" none, "-T2" less trace 2, "-T2M1" less its memory 1; "+", and "*" and "/" of complex traces, likewise
  offset?: number; // dB, after the math
  smoothing?: number; // complex channels: the moving average's width in % of the span; 0 or unset: off
}

export interface MarkerSetting {
  id: string;
  kind: MarkerKind;
  channel?: string; // the channel the marker reads; the trace's channel when unset
  x?: number;
  of?: string;
  db?: number;
  reference?: string;
  track?: boolean;
  trace_no?: number; // the trace the marker sits on, 1–12; trace 1 when unset
  memory?: number; // 1–4: on that memory of the trace
  enabled?: boolean; // false: switched off — not evaluated, no readout, not drawn
}

export type SFormat = "logmag" | "phase" | "delay" | "swr" | "mag" | "re" | "im" | "unwrap";

export const s_formats: { id: SFormat; label: string; unit: string }[] = [
  { id: "logmag", label: "Log mag", unit: "dB" },
  { id: "phase", label: "Phase", unit: "°" },
  { id: "unwrap", label: "Unwrapped phase", unit: "°" },
  { id: "delay", label: "Group delay", unit: "s" },
  { id: "swr", label: "SWR", unit: "" },
  { id: "mag", label: "Linear mag", unit: "" },
  { id: "re", label: "Real", unit: "" },
  { id: "im", label: "Imaginary", unit: "" },
];

/** "" for the unitless ones */
export function sFormatUnit(format: SFormat): string {
  return s_formats.find((candidate) => candidate.id === format)?.unit ?? "";
}

export type LimitKind = "upper" | "lower";

export type LimitInterp = "lin" | "log";

/** x in the frame's x unit, y in the line's unit */
export interface LimitPoint {
  x: number;
  y: number;
}

export interface LimitSetting {
  id: string;
  name?: string;
  kind: LimitKind;
  points: LimitPoint[]; // at least 2, the x strictly ascending
  interp?: LimitInterp; // linear in x or in log x, `lin` when unset
  unit: string; // the unit of y: the format's unit on a complex channel, the channel's unit on a real one, `dB` (relative)
  channel?: string; // the channel the line applies to; the trace's channel when unset
  trace_no?: number; // the layer-2 trace the line applies to, 1–12; trace 1 when unset
  relative?: boolean; // the y values are offsets from the reference
  reference?: string; // "ref_level" or a marker's id; a relative line needs one
  format?: SFormat; // the format an absolute line on a complex channel compares in; `logmag` when unset
}

/** f1…f2 in the frame's x unit, max in the format's unit */
export interface RippleBandSetting {
  f1: number;
  f2: number;
  max: number;
}

export interface RippleTableSetting {
  id: string; // R1…
  name?: string;
  trace_no?: number; // the layer-2 trace the table reads, 1–12; trace 1 when unset
  format?: SFormat; // the format the bands measure in; `logmag` when unset
  bands: RippleBandSetting[]; // 1–64
}

/** A measurement of another kind of data is cleared, a noise marker becomes a fixed one. */
export function unsuited(
  methods: MeasurementMethod[],
  settings: { measurement?: MeasurementSetting; markers: MarkerSetting[] },
  kind: DataKind,
): { measurement?: MeasurementSetting; markers?: MarkerSetting[] } | null {
  const patch: { measurement?: MeasurementSetting; markers?: MarkerSetting[] } = {};
  const id = settings.measurement?.id;
  // Before the list is there, nothing is known to be unsuited.
  if (id !== undefined && methods.length > 0 && !measurementsFor(methods, kind).some((method) => method.id === id)) {
    patch.measurement = undefined;
  }
  if (!applies.noise_marker.includes(kind) && settings.markers.some((marker) => marker.kind === "noise")) {
    patch.markers = settings.markers.map((marker) => (marker.kind === "noise" ? { ...marker, kind: "x" as const } : marker));
  }
  return Object.keys(patch).length === 0 ? null : patch;
}

export interface TimeGateSetting {
  on: boolean; // false: the gate does not apply
  start: number; // the gate's low edge, s
  stop: number; // the gate's high edge, s
  shape: "rect" | "normal" | "wide"; // hard edges, a Kaiser-edged window (β = 6) or a raised-cosine taper beyond each edge
  type: "bandpass" | "notch"; // keeps the interval or removes it
}

export interface TimeDomainSetting {
  mode: "off" | "lowpass_impulse" | "lowpass_step" | "bandpass";
  window: "rect" | "hamming" | "hann" | "kaiser";
  kaiser_beta: number; // the Kaiser window's β
  start?: number; // the time grid's low edge, s; unset: 0
  stop?: number; // the time grid's high edge, s; unset: the alias-free range's edge
  points: number; // the time grid's point count, 2–10001
  velocity_factor: number; // 0 < vf ≤ 1, for the distance
  dtf_threshold: number; // the distance-to-fault threshold, dB re full reflection
  gate?: TimeGateSetting; // the time gate; unset: none
}

export const time_defaults: TimeDomainSetting = {
  mode: "off",
  window: "rect",
  kaiser_beta: 6,
  points: 1001,
  velocity_factor: 1,
  dtf_threshold: -30,
};

/** What the browser holds: the settings sent and the number of the trace a measurement turned to average. */
export type HeldSettings = StreamSettings & { raised?: number };

export interface StreamSettings {
  traces: TraceSetting[];
  excursion: number;
  markers: MarkerSetting[];
  measurement?: MeasurementSetting;
  limits?: LimitSetting[];
  ripple?: RippleTableSetting[];
  time_domain?: TimeDomainSetting; // the time domain transform; unset or mode `off`: off
  delay_aperture?: number; // the group delay aperture's value; 2 by default
  delay_aperture_unit?: "pts" | "hz"; // points either side or a frequency span; `pts` by default
  stop_on_fail?: boolean; // a failing frame stops the device's continuous run
  transducers?: TransducerSetting[];
  level_offset?: number; // dB added to every level; 0 or unset: none
  port_extension?: ExtensionSetting; // the port extension of an S-parameter stream; off when unset
  fixtures?: FixtureSetting[];
  reference_ohm?: number; // of an S-parameter stream; 50 when unset
  spectrum?: SpectrumSetting; // a computed spectrum stream's FFT settings; unset: the defaults
  iq_view?: IqViewSetting; // a computed IQ view stream's capture settings; unset: the defaults
}

/** Span in s, offset and bandwidth in Hz; 0 or unset is the default. */
export interface IqViewSetting {
  span?: number;
  offset?: number;
  bandwidth?: number;
  demod?: "off" | "am" | "fm" | "pm";
  source?: string; // the IQ stream's channel; unset: the first
  low_pass?: number; // Hz of the post-detection low-pass, 0 or unset: off
  high_pass?: number; // Hz of the post-detection high-pass, 0 or unset: off
  deemphasis?: number; // s of the FM de-emphasis: 0, 50e-6 or 75e-6
}

/** rbw 0 or unset is automatic. */
export interface SpectrumSetting {
  rbw?: number;
  window?: "rectangle" | "hann" | "blackman_harris" | "flat_top";
  detector?: "average" | "peak";
}

/** Unset fields are none. */
export interface PortExtensionSetting {
  delay?: number; // s
  loss?: number; // dB at loss_hz, growing with the square root of the frequency
  loss_hz?: number; // Hz, 1e9 when unset
  dc_loss?: number; // dB
  velocity_factor?: number; // of the UI's length field only, 1 when unset
}

export interface ExtensionSetting {
  on: boolean;
  ports: [PortExtensionSetting, PortExtensionSetting];
}

/** The points are [Hz, then re and im of S11, S21, S12, S22]. */
export interface FixtureSetting {
  name: string;
  port: 1 | 2;
  mode: "deembed" | "embed";
  vna_side: 1 | 2; // the file's port that faces the VNA
  enabled?: boolean; // true when unset
  points: number[][];
}

/** It then applies before the one it passed; the same list when the port has none before it. */
export function moveFixtureUp(fixtures: FixtureSetting[], index: number): FixtureSetting[] {
  const before = fixtures.slice(0, index).map((other) => other.port).lastIndexOf(fixtures[index].port);
  if (before < 0) {
    return fixtures;
  }
  const next = [...fixtures];
  [next[before], next[index]] = [next[index], next[before]];
  return next;
}

export type TransducerKind = "loss" | "gain" | "antenna";

/** The points are [Hz, dB], ascending in Hz. */
export interface TransducerSetting {
  name: string;
  enabled?: boolean; // true when unset
  kind: TransducerKind;
  points: [number, number][];
}

/** A 0 dB loss across the window in Hz, named by the lowest free `T<n>`. */
export function newTransducer(factors: TransducerSetting[], from: number, to: number): TransducerSetting {
  let number = 1;
  while (factors.some((factor) => factor.name === `T${number}`)) {
    number++;
  }
  const low = Math.max(from, 1); // the table interpolates over log f
  return { name: `T${number}`, enabled: true, kind: "loss", points: [[low, 0], [Math.max(to, low + 1), 0]] };
}

/** `nan`, `inf` and `-inf` stand for the values no number holds; `delay` in s, `unwrap` in °. */
export interface PointFormats {
  logmag: number | string;
  mag: number | string;
  phase: number | string;
  unwrap: number | string;
  re: number | string;
  im: number | string;
  swr: number | string;
  rl: number | string;
  z_r: number | string;
  z_x: number | string;
  z_mag: number | string;
  g: number | string;
  b: number | string;
  y_mag: number | string;
  delay: number | string;
}

export interface Readout {
  id: string;
  channel: string;
  found: boolean;
  unit: string;
  x?: number;
  y?: number | { re: number; im: number };
  formats?: PointFormats | null; // every format of the point on a complex channel; absent on a real one
  dx?: number;
  dy?: number;
  left?: number;
  right?: number;
  bandwidth?: number;
  noise?: number;
  noise_unit?: string;
  warnings: string[];
  memory?: number; // read on that memory of the trace
}

export interface TraceEntry {
  id: number;
  source: string; // the trace's resolved channel id
  mode: TraceMode;
  average_count: number;
  count: number;
  sweeps: number;
  math_reason?: string; // why the trace's math did not apply to this frame, absent when it did or is off
}

export interface LimitEntry {
  id: string;
  name: string;
  passed?: boolean; // absent when the line was skipped, carrying the reason
  worst_margin?: number | string; // the smallest margin; `inf`, `-inf` and `nan` for the values no number holds
  worst_x?: number;
  ranges?: [number, number][];
  segments?: { state: LimitState; margin: number | null }[]; // one per pair of the line's points
  unit?: string; // the unit the margins are in
  reason: string; // why the line was skipped, "" when it was evaluated
}

export interface LimitsReport {
  passed?: boolean; // absent: a line was skipped and none failed
  lines: LimitEntry[];
}

export interface RippleBandResult {
  f1: number;
  f2: number;
  max: number;
  passed: boolean;
  reason: string; // why the band holds no point, "" otherwise
  measured?: number | string; // the peak-to-peak in the table's unit, absent without a point; `inf` for an infinite one
}

export interface RippleTableResult {
  id: string;
  name: string;
  reason: string; // why the table was skipped, "" when it was evaluated
  passed?: boolean; // absent when the table was skipped
  unit?: string; // the unit the measured ripples are in
  bands?: RippleBandResult[];
}

export interface RippleReport {
  passed?: boolean; // absent: a table was skipped and none failed
  tables: RippleTableResult[];
}

export interface TimeDomainFault {
  distance: number; // m
  level_db: number; // dB re full reflection
}

/** m/s, exact */
export const speed_of_light = 299792458;

/** 2·d/(vf·c) for a reflection's round trip, d/(vf·c) for a transmission. */
export function secondsOfDistance(distance: number, velocityFactor: number, reflection = true): number {
  return (distance / (velocityFactor * speed_of_light)) * (reflection ? 2 : 1);
}

/** The inverse of `secondsOfDistance`. */
export function distanceOfSeconds(seconds: number, velocityFactor: number, reflection = true): number {
  return (seconds * velocityFactor * speed_of_light) / (reflection ? 2 : 1);
}

/** A non-finite number reads `"nan"`. */
export interface TimeDomainReadout {
  mode: string; // the mode that produced it
  reason: string; // why the transform refused, "" when it computed
  warnings: string[]; // the reasons it carried, e.g. a NaN point treated as 0
  time: (number | string)[]; // the time grid, s, one per output point
  distance: Record<string, (number | string)[]>; // the distance grid in m, keyed `reflection` and `transmission`
  channels: ChannelArrays; // the response of each channel of the frame, null for a real one
  faults: TimeDomainFault[][]; // the distance-to-fault list of each channel, empty for a transmission
}

/** null for a real channel */
export type ChannelArrays = ((number | string)[] | null)[];

export interface MeasureHeader {
  traces: TraceEntry[]; // one per non-blank trace, in trace-number order — the frame's per-trace channels
  device_trace_mode?: string;
  markers: Readout[];
  measurement?: Measurement | null;
  limits?: LimitsReport | null;
  ripple?: RippleReport | null;
  delay?: ChannelArrays | null; // the group delay of each channel of the frame, in seconds
  unwrap?: ChannelArrays | null; // the unwrapped phase likewise, in °
  time_domain?: TimeDomainReadout | null; // the time domain's result, present only when the mode is other than `off`
  time_gate?: { start: number; stop: number } | null; // the gate's interval in s, present only when the gate is on
  level_offset?: number; // dB added to the levels; absent when 0
  transducers?: { factors: { name: string; kind: TransducerKind }[]; revision?: number; warnings: string[] } | null; // present while the chain applies
  deembed?: { warnings: string[] } | null; // present while the port extension or a fixture is on
}

export function timeDomainNotice(header: MeasureHeader | null | undefined): { reason: string; warnings: string[] } {
  return { reason: header?.time_domain?.reason ?? "", warnings: header?.time_domain?.warnings ?? [] };
}

export const trace_modes: { id: TraceMode; label: string }[] = [
  { id: "clear_write", label: "Clear/write" },
  { id: "average", label: "Average" },
  { id: "max_hold", label: "Max hold" },
  { id: "min_hold", label: "Min hold" },
  { id: "view", label: "View" },
  { id: "blank", label: "Blank" },
];

export interface LimitCorner {
  passed: boolean;
  worst: number;
  unit: string;
}

export interface DetectorChange {
  id: string;
  value: string;
  label: string;
}

export interface AnswerMarker {
  id: string;
  kind: MarkerKind;
  channel?: string;
  trace_no?: number;
  memory?: number;
  x?: number;
  of?: string;
  db?: number;
  reference?: string;
  track?: boolean;
  enabled?: boolean;
}

export function measureOfFrame(frame: DecodedFrame | null): MeasureHeader | null {
  return (frame?.header as { measure?: MeasureHeader } | undefined)?.measure ?? null;
}

/** The same check as the trace math's axis rule. */
export function sameAxis(a: Axis | undefined, b: Axis | undefined): boolean {
  if (a === undefined || b === undefined) {
    return a === b;
  }
  // A grid axis never equals a points axis, as on the server (measure/processor.cpp).
  if (a.unit !== b.unit || (a.points !== undefined) !== (b.points !== undefined)) {
    return false;
  }
  if (a.points !== undefined) {
    const left = a.points;
    const right = b.points ?? [];
    return left.length === right.length && left.every((value, index) => value === right[index]);
  }
  return a.start === b.start && a.stop === b.stop && a.count === b.count;
}

export function decodeBytes(base64: string): Uint8Array {
  const text = atob(base64);
  const bytes = new Uint8Array(text.length);
  for (let index = 0; index < text.length; ++index) {
    bytes[index] = text.charCodeAt(index);
  }
  return bytes;
}

export function decodeFile(base64: string): DecodedFrame {
  return decodeFrame(decodeBytes(base64).buffer as ArrayBuffer);
}

export async function encodeFile(file: File): Promise<string> {
  const bytes = new Uint8Array(await file.arrayBuffer());
  let text = "";
  for (const byte of bytes) {
    text += String.fromCharCode(byte);
  }
  return btoa(text);
}

/** The midpoint of start and stop where the device has no centre; 0 without either. */
export function windowCentre(schema: SchemaJson, values: Record<string, JsonValue | undefined>): number {
  const number = (tag: string): number | null => {
    const parameter = (schema.parameters ?? []).find((candidate) => candidate.tag === tag);
    const value = parameter === undefined ? undefined : values[parameter.id];
    return typeof value === "number" && Number.isFinite(value) ? value : null;
  };
  const centre = number("spectrum.center");
  if (centre !== null) {
    return centre;
  }
  const start = number("spectrum.start");
  const stop = number("spectrum.stop");
  return start !== null && stop !== null ? (start + stop) / 2 : 0;
}

export interface MemoryNote {
  name: string;
  frame: DecodedFrame;
}

export interface CornerRow {
  id: string;
  active: boolean;
  found: boolean;
  x: string; // the mantissa of the x in its unit
  xu: string; // the x unit
  y: string; // the level
  yu: string; // the channel unit, or `dB ∠ phase°` for a complex value
  delta: string; // `Δ 1.6 MHz / −3.52 dB` for a delta marker, "" for none
  extra: string; // the crossings and BW of an N dB down marker or the density of a noise marker, "" for none
  warn: string; // the warnings of a found marker joined with "; ", "" for none
  note: string; // `not found — the warnings`, "" for a found marker
}
