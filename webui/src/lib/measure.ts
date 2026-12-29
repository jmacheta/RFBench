import { applies, type DataKind } from "./data_kind";
import type { LimitPiece, LimitState } from "./plot";
import { measurementsFor, type Measurement, type MeasurementMethod, type MeasurementSetting } from "./measurement";
import { formatParts, formatSI, formatValue, levelNumber, levelText, numberText, readoutParts, readoutText } from "./format";
import { type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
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

export function nextRippleId(tables: RippleTableSetting[]): string {
  let highest = 0;
  for (const table of tables) {
    const number = Number.parseInt(table.id.slice(1), 10);
    if (Number.isFinite(number)) {
      highest = Math.max(highest, number);
    }
  }
  return `R${highest + 1}`;
}

/** `T1 · Log mag · 2 bands` */
export function rippleSummary(table: RippleTableSetting, trace = `T${table.trace_no ?? 1}`): string {
  const label = s_formats.find((candidate) => candidate.id === (table.format ?? "logmag"))?.label ?? "Log mag";
  const bands = table.bands.length;
  return [trace, label, `${bands} ${bands === 1 ? "band" : "bands"}`].join(" · ");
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
  trace_mode?: TraceMode; // the mirror of the lowest-numbered entry, absent when it has none
  average_count?: number;
  count?: number;
  sweeps?: number;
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

/** The one picked while it exists, otherwise the newest; "" when there is none. */
export function activeMarker(markers: MarkerSetting[], picked: string): string {
  return markers.some((marker) => marker.id === picked) ? picked : (markers.at(-1)?.id ?? "");
}

export function nextMarkerId(markers: MarkerSetting[]): string {
  let highest = 0;
  for (const marker of markers) {
    const number = Number.parseInt(marker.id.slice(1), 10);
    if (Number.isFinite(number)) {
      highest = Math.max(highest, number);
    }
  }
  return `M${highest + 1}`;
}

/** Placed from an earlier marker, which `of` names. */
export const isRelative = (kind: MarkerKind): boolean => kind === "next_peak" || kind === "peak_left" || kind === "peak_right" || kind === "ndb";

/** A relative kind needs a marker (the newest by default) and inherits its trace and channel, so both resolve on the same one. */
export function addMarker(markers: MarkerSetting[], kind: MarkerKind, value?: number, of = markers.at(-1)?.id): MarkerSetting[] {
  const id = nextMarkerId(markers);
  const source = markers.find((marker) => marker.id === of);
  const known = source !== undefined;
  const inherited: Pick<MarkerSetting, "channel" | "trace_no"> = {};
  if (source?.channel !== undefined) {
    inherited.channel = source.channel;
  }
  if (source?.trace_no !== undefined) {
    inherited.trace_no = source.trace_no;
  }
  switch (kind) {
    case "peak":
    case "min":
      return [...markers, { id, kind }];
    case "x":
    case "noise":
      return [...markers, { id, kind, x: value ?? 0 }];
    case "next_peak":
    case "peak_left":
    case "peak_right":
      return known ? [...markers, { id, kind, ...inherited, of }] : markers;
    case "ndb":
      return known ? [...markers, { id, kind, ...inherited, of, db: value ?? 3 }] : markers;
  }
}

/** Switched off, its search runs once more and it stays there. */
export function setTrack(markers: MarkerSetting[], id: string, track: boolean): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, track: track ? undefined : false } : marker));
}

/** Also the markers placed relative to it (and theirs), and the deltas to them. */
export function deleteMarker(markers: MarkerSetting[], id: string): MarkerSetting[] {
  const gone = new Set([id]);
  const kept: MarkerSetting[] = [];
  for (const marker of markers) {
    if (gone.has(marker.id) || (marker.of !== undefined && gone.has(marker.of))) {
      gone.add(marker.id);
      continue;
    }
    kept.push(marker);
  }
  return kept.map((marker) => (marker.reference !== undefined && gone.has(marker.reference) ? { ...marker, reference: undefined } : marker));
}

/** `reference` is an earlier marker's id, or "" for none. */
export function setReference(markers: MarkerSetting[], id: string, reference: string): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, reference: reference === "" ? undefined : reference } : marker));
}

export function nextLimitId(lines: LimitSetting[]): string {
  let highest = 0;
  for (const line of lines) {
    const number = Number.parseInt(line.id.slice(1), 10);
    if (Number.isFinite(number)) {
      highest = Math.max(highest, number);
    }
  }
  return `L${highest + 1}`;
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

export interface LimitCorner {
  passed: boolean;
  worst: number;
  unit: string;
}

/** `inf` and `-inf` become the infinities, anything else NaN. */
function marginNumber(value: number | string | undefined): number | undefined {
  if (value === undefined) {
    return undefined;
  }
  return typeof value === "number" ? value : formatNumber(value);
}

export function worstLimit(report: LimitsReport | null | undefined): LimitCorner | null {
  if (report === null || report === undefined) {
    return null;
  }
  let worst: LimitCorner | null = null;
  for (const line of report.lines) {
    const margin = marginNumber(line.worst_margin);
    if (margin === undefined || Number.isNaN(margin)) {
      continue;
    }
    if (worst === null || margin < worst.worst) {
      worst = { passed: report.passed !== false, worst: margin, unit: marginUnit(line.unit ?? "") };
    }
  }
  return worst;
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

/** Tagged `spectrum.detector` with the id `<id>.detector`, else the stream's `detector` for `trace[1]`. */
export function detectorParameter(schema: SchemaJson | null, channel: string): SchemaParameter | undefined {
  const parameters = schema?.parameters ?? [];
  const own = parameters.find((parameter) => parameter.tag === "spectrum.detector" && parameter.id === `${channel}.detector`);
  if (own !== undefined) {
    return own;
  }
  return channel === "trace[1]" ? parameters.find((parameter) => parameter.tag === "spectrum.detector") : undefined;
}

export interface DetectorChange {
  id: string;
  value: string;
  label: string;
}

/** The RMS detector first; null when the detector is one already or the device offers none. */
export function noiseDetector(schema: SchemaJson | null, channel: string, values: Record<string, JsonValue>): DetectorChange | null {
  const parameter = detectorParameter(schema, channel);
  const suited = ["rms", "sample"].flatMap((name) => (parameter?.choices ?? []).filter((choice) => (choice.tag_value || choice.id) === name));
  if (parameter === undefined || parameter.access === "read" || suited.length === 0 || suited.some((choice) => choice.id === values[parameter.id])) {
    return null;
  }
  return { id: parameter.id, value: suited[0].id, label: suited[0].label || suited[0].id };
}

export const marker_kinds: MarkerKind[] = ["peak", "min", "next_peak", "peak_left", "peak_right", "x", "noise", "ndb"];

export function markerKindLabel(kind: MarkerKind): string {
  switch (kind) {
    case "x":
      return "Fixed";
    case "peak":
      return "Peak";
    case "min":
      return "Min";
    case "next_peak":
      return "Next peak";
    case "peak_left":
      return "Peak left";
    case "peak_right":
      return "Peak right";
    case "ndb":
      return "N dB down";
    case "noise":
      return "Noise";
  }
}

export function markerSummary(marker: MarkerSetting, place = ""): string {
  const parts = [markerKindLabel(marker.kind), ...(place === "" ? [] : [place])];
  if (marker.reference !== undefined && marker.reference !== "") {
    parts.push(`Δ ${marker.reference}`);
  }
  if (marker.enabled === false) {
    parts.push("off");
  }
  return parts.join(" · ");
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

/** The server's effective list after the chain rule. */
export function adoptMarkers(answer: AnswerMarker[] | undefined): MarkerSetting[] {
  return (answer ?? []).map((marker) => {
    const out: MarkerSetting = { id: marker.id, kind: marker.kind };
    if (marker.channel !== undefined) {
      out.channel = marker.channel;
    }
    if (marker.memory !== undefined) {
      out.memory = marker.memory;
    }
    if (marker.trace_no !== undefined) {
      out.trace_no = marker.trace_no;
    }
    if (marker.x !== undefined) {
      out.x = marker.x;
    }
    if (marker.of !== undefined) {
      out.of = marker.of;
    }
    if (marker.db !== undefined) {
      out.db = marker.db;
    }
    if (marker.reference !== undefined) {
      out.reference = marker.reference;
    }
    if (marker.track !== undefined) {
      out.track = marker.track;
    }
    if (marker.enabled !== undefined) {
      out.enabled = marker.enabled;
    }
    return out;
  });
}

/** A tracking marker becomes a fixed one there; without a marker a new one is added. */
export function placeMarker(markers: MarkerSetting[], activeId: string, x: number, channel?: string, traceNo?: number): MarkerSetting[] {
  const placed = channel === undefined ? {} : { channel };
  if (activeId === "") {
    const onTrace = traceNo === undefined ? {} : { trace_no: traceNo };
    return [...markers, { id: nextMarkerId(markers), kind: "x", ...placed, ...onTrace, x }];
  }
  return markers.map((marker) => {
    if (marker.id !== activeId) {
      return marker;
    }
    if (marker.kind === "x" || marker.kind === "noise") {
      return { ...marker, ...placed, x };
    }
    return { id: marker.id, kind: "x", ...placed, x, reference: marker.reference, trace_no: marker.trace_no, ...(marker.memory === undefined ? {} : { memory: marker.memory }) };
  });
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

/** `T1 average 7/10`, `T2 max hold 12 of 14 sweeps`, `T3 view`, then `on device average`. */
export function measureSegments(measure: MeasureHeader | null, name = (id: number): string => `T${id}`): string[] {
  if (measure === null) {
    return [];
  }
  const segments: string[] = [];
  for (const entry of measure.traces) {
    const missed = entry.sweeps > entry.count;
    switch (entry.mode) {
      case "average": {
        let text = `${name(entry.id)} average ${Math.min(entry.count, entry.average_count)}/${entry.average_count}`;
        if (missed) {
          text += `, ${entry.sweeps - entry.count} sweeps missed`;
        }
        segments.push(text);
        break;
      }
      case "max_hold":
      case "min_hold": {
        const hold = entry.mode === "max_hold" ? "max hold" : "min hold";
        segments.push(
          missed ? `${name(entry.id)} ${hold} ${entry.count} of ${entry.sweeps} sweeps` : `${name(entry.id)} ${hold} ${entry.count} ${entry.count === 1 ? "sweep" : "sweeps"}`,
        );
        break;
      }
      case "view":
        segments.push(`${name(entry.id)} view`);
        break;
      case "clear_write":
      case "blank":
        break; // a clear_write trace does not process and a blank one carries no entry
    }
  }
  if (measure.device_trace_mode !== undefined) {
    segments.push(`on device ${measure.device_trace_mode.replace("_", " ")}`);
  }
  if (measure.level_offset !== undefined) {
    segments.push(`level offset ${numberText(measure.level_offset)} dB`);
  }
  const chain = measure.transducers;
  if (chain !== null && chain !== undefined) {
    segments.push(`transducers ${chain.factors.map((factor) => factor.name).join(", ")}`, ...chain.warnings);
  }
  segments.push(...(measure.deembed?.warnings ?? []));
  return segments;
}

export function calibrationText(frame: DecodedFrame, schema: SchemaJson): string[] {
  const provenance = frame.header.provenance;
  const texts: string[] = [];
  for (const parameter of schema.parameters ?? []) {
    if (parameter.tag === "vna.calibration" && provenance[parameter.id] !== undefined) {
      texts.push(`calibration ${formatValue(provenance[parameter.id])}`);
    }
    if (parameter.tag === "correction.transducer" && parameter.type === "boolean" && provenance[parameter.id] === true) {
      const prefix = parameter.id.slice(0, parameter.id.lastIndexOf("."));
      const select = (schema.parameters ?? []).find((other) => other.tag === "correction.transducer" && other.type === "choice" && other.id.startsWith(`${prefix}.`));
      const chosen = select === undefined ? undefined : provenance[select.id];
      const label = select?.choices?.find((choice) => choice.id === chosen)?.label ?? (chosen === undefined ? "" : formatValue(chosen));
      texts.push(label === "" ? "transducer on" : `transducer ${label}`);
    }
  }
  if (frame.header.uncalibrated) {
    texts.push("uncalibrated");
  }
  return texts;
}

export interface MemoryNote {
  name: string;
  frame: DecodedFrame;
}

/** `12:03:44`, or "" without a valid time */
export function clockOf(frame: DecodedFrame): string {
  const time = new Date(frame.header.time);
  return Number.isNaN(time.getTime()) ? "" : time.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

/** "" for a device's trace */
function rbwOfFft(frame: DecodedFrame): string {
  const rbw = frame.header.provenance["fft.rbw"];
  if (typeof rbw !== "number") {
    return "";
  }
  const parts = formatSI(rbw, "Hz");
  return `RBW ${parts.mantissa} ${parts.unit}`;
}

export function provenanceLine(frame: DecodedFrame, schema: SchemaJson, memories: MemoryNote[] = [], name?: (id: number) => string): string {
  const sweep = frame.header.device_sweep_count ?? frame.header.sequence;
  const shown = memories.map((memory) => {
    const clock = clockOf(memory.frame);
    return clock === "" ? memory.name : `${memory.name} · ${clock}`;
  });
  return [clockOf(frame), `sweep ${sweep}`, rbwOfFft(frame), ...measureSegments(measureOfFrame(frame), name), ...shown, ...calibrationText(frame, schema)]
    .filter((part) => part !== "")
    .join(" · ");
}

/** the prefixes the plot scales a Hz axis to (lib/plot.ts) */
const x_factors: Record<string, number> = { kHz: 1e3, MHz: 1e6, GHz: 1e9 };

export function plotX(x: number, plotUnit: string): number {
  return x / (x_factors[plotUnit] ?? 1);
}

export function frameX(x: number, plotUnit: string): number {
  return x * (x_factors[plotUnit] ?? 1);
}

/** A complex value reads as its magnitude in dB, as the plot draws it. */
export function plotLevel(y: Readout["y"]): number | null {
  if (y === undefined) {
    return null;
  }
  if (typeof y === "number") {
    return y;
  }
  return 10 * Math.log10(y.re * y.re + y.im * y.im);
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

/** `inf` and `-inf` become the infinities, anything else NaN. */
function formatNumber(value: number | string | undefined): number {
  if (typeof value === "number") {
    return value;
  }
  return value === "inf" ? Infinity : value === "-inf" ? -Infinity : NaN;
}

export function cornerNumber(value: number, digits = 2): string {
  if (Number.isFinite(value)) {
    return numberText(value.toFixed(digits));
  }
  return value === Infinity ? "∞" : value === -Infinity ? "−∞" : "—";
}

/** R and the L or C in series or in parallel that have the point's impedance. */
function lumped(num: (key: keyof PointFormats) => number, series: boolean, omega: number): { y: string; yu: string } {
  const resistance = series ? num("z_r") : 1 / num("g");
  const reactive = series ? num("z_x") : num("b");
  if (!Number.isFinite(reactive) || !(omega > 0)) {
    return { y: "—", yu: "" };
  }
  const inductive = reactive > 0 === series;
  const part = formatParts(inductive === series ? Math.abs(reactive) / omega : 1 / (omega * Math.abs(reactive)), inductive ? "H" : "F", 4);
  return { y: `${cornerNumber(resistance)} Ω ${series ? "+" : "∥"} ${part.mantissa}`, yu: part.unit };
}

/** The server's `formats` of the point: the browser computes no format. */
function complexCorner(formats: PointFormats | null | undefined, format: string | undefined, frequency: number): { y: string; yu: string } {
  if (formats === null || formats === undefined) {
    return { y: "—", yu: "" };
  }
  const num = (key: keyof PointFormats): number => formatNumber(formats[key]);
  switch (format) {
    case "phase":
      return { y: cornerNumber(num("phase"), 1), yu: "°" };
    case "vswr":
      return { y: cornerNumber(num("swr")), yu: "" };
    case "returnloss":
      return { y: cornerNumber(num("rl")), yu: "dB" };
    case "delay": {
      const seconds = num("delay");
      if (!Number.isFinite(seconds)) {
        return { y: "—", yu: "" };
      }
      const parts = formatParts(seconds, "s");
      return { y: parts.mantissa, yu: parts.unit };
    }
    case "smith": {
      const z = { r: num("z_r"), x: num("z_x") };
      return Number.isFinite(z.r) && Number.isFinite(z.x)
        ? { y: `${cornerNumber(z.r)} ${z.x < 0 ? "−" : "+"} j${cornerNumber(Math.abs(z.x))}`, yu: "Ω" }
        : { y: "∞", yu: "Ω" };
    }
    case "smith_series":
    case "smith_parallel":
      return lumped(num, format === "smith_series", 2 * Math.PI * frequency);
    case "smith_z_mag":
      return { y: cornerNumber(num("z_mag")), yu: "Ω |Z|" };
    case "smith_y": {
      const y = { g: num("g") * 1000, b: num("b") * 1000 };
      return Number.isFinite(y.g) && Number.isFinite(y.b)
        ? { y: `${cornerNumber(y.g)} ${y.b < 0 ? "−" : "+"} j${cornerNumber(Math.abs(y.b))}`, yu: "mS" }
        : { y: "∞", yu: "mS" };
    }
    case "smith_y_mag":
      return { y: cornerNumber(num("y_mag") * 1000), yu: "mS |Y|" };
    case "polar":
      return { y: cornerNumber(num("mag"), 4), yu: `∠ ${cornerNumber(num("phase"), 1)}°` };
    default:
      return { y: cornerNumber(num("logmag")), yu: `dB ∠ ${cornerNumber(num("phase"), 1)}°` };
  }
}

export function cornerRows(readouts: Readout[], xUnit: string, activeId: string, step: number, format?: string): CornerRow[] {
  return readouts.map((readout) => {
    const base = { id: readout.id, active: readout.id === activeId, found: readout.found };
    if (!readout.found) {
      const warnings = readout.warnings.join("; ");
      return { ...base, x: "", xu: "", y: "", yu: "", delta: "", extra: "", warn: "", note: warnings === "" ? "not found" : `not found — ${warnings}` };
    }
    const x = readoutParts(readout.x ?? 0, xUnit, step);
    let y = "";
    let yu = readout.unit;
    if (typeof readout.y === "number") {
      y = levelNumber(readout.y, readout.unit);
    } else if (readout.y !== undefined) {
      const complex = complexCorner(readout.formats, format, xUnit === "Hz" ? (readout.x ?? 0) : 0);
      y = complex.y;
      yu = complex.yu;
    }
    const delta =
      readout.dx !== undefined && readout.dy !== undefined
        ? `Δ ${readoutText(readout.dx, xUnit, step)} / ${levelText(readout.dy, "dB")}`
        : "";
    const si = (value: number): string => readoutText(value, xUnit, step);
    const extra =
      readout.left !== undefined && readout.right !== undefined && readout.bandwidth !== undefined
        ? `${si(readout.left)} – ${si(readout.right)}, BW ${si(readout.bandwidth)}`
        : readout.noise !== undefined
          ? levelText(readout.noise, `${readout.unit}/Hz`)
          : "";
    return { ...base, x: x.mantissa, xu: x.unit, y, yu, delta, extra, warn: readout.warnings.join("; "), note: "" };
  });
}

/** By `channel`, else the delivered channel of its trace, else the first with the trace's source: a blank trace is not delivered. */
export function readoutChannelIndex(
  readout: Readout,
  setting: MarkerSetting | undefined,
  channelIds: string[],
  header: MeasureHeader | null,
  traces: TraceSetting[],
  firstChannel: string,
): number | null {
  if (!readout.found || (setting?.memory ?? 0) > 0) {
    return null;
  }
  if (setting?.channel !== undefined && setting.channel !== "") {
    return channelIds.includes(setting.channel) ? channelIds.indexOf(setting.channel) : null;
  }
  const traceNo = setting?.trace_no ?? 1;
  const entry = header?.traces.findIndex((candidate) => candidate.id === traceNo) ?? -1;
  if (entry >= 0) {
    return entry;
  }
  const source = traces.find((trace) => trace.id === traceNo)?.source ?? firstChannel;
  return channelIds.includes(source) ? channelIds.indexOf(source) : null;
}
