/**
 * Layer 2 in the web UI: the settings a client sends with `measure.set`, the marker list edits, and the texts of the
 * `measure` header of a processed frame. Pure functions, no Svelte.
 */

import { applies, type DataKind } from "./data_kind";
import { formatParts, formatSI, formatValue, levelNumber, levelText, numberText, readoutParts, readoutText } from "./format";
import { type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
import { decodeFrame, type Axis, type DecodedFrame } from "./protocol";

export type TraceMode = "clear_write" | "average" | "max_hold" | "min_hold" | "view" | "blank";
export type MarkerKind = "x" | "peak" | "min" | "next_peak" | "peak_left" | "peak_right" | "ndb" | "noise";

/** One layer-2 trace as `measure.set` takes it; its number is its id. */
export interface TraceSetting {
  id: number; // 1–6
  source?: string; // the channel it processes; the stream's first when unset
  mode: TraceMode;
  count?: number; // the average count, 2–10000, used by `average`
  math?: string; // "" none, "T<n>" Ta − Tb, "+T<n>" Ta + Tb in power, "MEM1"–"MEM4" Ta − MEMn
}

/** One marker as `measure.set` takes it. */
export interface MarkerSetting {
  id: string;
  kind: MarkerKind;
  channel?: string; // the channel the marker reads; the trace's channel when unset
  x?: number;
  of?: string;
  db?: number;
  reference?: string;
  track?: boolean;
  trace?: string; // the memory slot the marker sits on; the live trace when unset
  trace_no?: number; // the layer-2 trace the live marker sits on, 1–6; trace 1 when unset
  enabled?: boolean; // false: switched off — not evaluated, no readout, not drawn
}

/** One measurement as `measure.set` takes it; the fields of the other kinds are optional. */
export interface MeasurementSetting {
  id: string; // "channel_power", "aclr", "obw", "cnr", "harmonics", "toi" or "peak_table"
  start?: number; // the window's low edge, in the frame's x unit
  stop?: number; // the window's high edge, in the frame's x unit
  gate_start?: number; // gate: the gate's low edge in s; unset: the window's low edge
  gate_stop?: number; // gate: the gate's high edge in s; unset: the window's high edge
  adjacent?: { offset: number; bandwidth: number }[]; // aclr: the adjacent channels, up to 4 pairs
  mode?: "percent" | "db_down"; // obw: the x % power mode (the default) or the x dB down mode
  percent?: number; // obw: the share of the power, 0–100
  db_down?: number; // obw: the drop below the peak, dB
  noise_offset?: number; // cnr: the noise band's centre offset from the carrier's centre, x unit
  noise_bandwidth?: number; // cnr: the noise band's width, x unit
  fundamental?: number; // harmonics: the given fundamental, x unit; unset: the highest point
  count?: number; // harmonics: the number of harmonics, 2–10
  window?: number; // harmonics, toi: the search half-width around each expected frequency
  tone1?: number; // toi: the given first tone, x unit; unset with tone2: the two highest peaks
  tone2?: number; // toi: the given second tone, x unit
  peaks?: number; // peak_table: the number of peaks, 1–100
  threshold?: number; // peak_table: the level threshold in the channel's unit; burst: the absolute on/off threshold; unset: none
  db?: number; // burst: the on/off threshold's drop below the peak, dB
  length?: number; // cable_loss: the cable's length in m; unset: no per-metre result
  carrier?: number; // phase_noise, spurious: the carrier, x unit; unset: the highest point
  offsets?: number[]; // phase_noise: the offsets from the carrier; unset: 1k, 10k, 100k, 1M
  offset_limits?: (number | null)[]; // phase_noise: the limit of each offset in dBc/Hz; null: none
  sides?: "both" | "better"; // phase_noise: the mean of both sidebands or the lower one
  int_start?: number; // phase_noise: the jitter integral's offsets; unset: 3 RBW
  int_stop?: number; // unset: the farthest offset the span covers on both sides
  reference?: "channel_power" | "peak"; // sem: what dBc is against
  segments?: MaskSegment[]; // sem: the mask
  ranges?: SpurRange[]; // spurious: the ranges searched
  margin?: number; // spurious: peaks above limit − margin are listed, dB
  exclude?: number; // spurious: the distance from the carrier that is skipped; 0: none
}

/** One segment of an emission mask: the distances from the carrier channel's centre, and its limit. */
export interface MaskSegment {
  start: number;
  stop: number;
  side?: "both" | "lower" | "upper"; // unset: both
  dbc?: number; // relative to the reference; with dbm, the stricter applies
  dbm?: number; // in the channel's unit
  ibw?: number; // the integration bandwidth; unset or 0: the trace's RBW
}

/** One range of a spurious search. */
export interface SpurRange {
  start: number;
  stop: number;
  limit: number; // in the channel's unit
  // Only the run over all ranges (`spurious.run`) reads these; unset: the device's.
  rbw?: number;
  attenuation?: number;
  ref_level?: number;
}

/** The result of `spurious.run`. */
export interface SpurRunResult {
  passed: boolean | null;
  unit: string;
  carrier: number | null;
  found: number;
  ranges: (SpurRange & { passed: boolean | null; found: number; sweeps: number })[];
  spurs: { x: number; level: number; limit: number; margin: number; range: number; harmonic: number }[];
  warnings: string[];
}

/** The settings fields a measurement's kind takes; `hz` and `s` fields show the schema's x unit, `level` the channel's. */
export type MeasurementFieldUnit = "hz" | "s" | "m" | "percent" | "db" | "level" | "";

/** One settings field of a measurement descriptor. */
export interface MeasurementField {
  id: "start" | "stop" | "gate_start" | "gate_stop" | "percent" | "db_down" | "db" | "noise_offset" | "noise_bandwidth" | "fundamental" | "count" | "window" | "tone1" | "tone2" | "peaks" | "threshold" | "length" | "carrier" | "int_start" | "int_stop" | "margin" | "exclude";
  label: string;
  unit: MeasurementFieldUnit;
  optional?: boolean; // an empty box leaves the field unset
}

/** One measurement the server computes, with its settings fields. */
export interface MeasurementDescriptor {
  id: string;
  label: string;
  fields: MeasurementField[];
  data: DataKind[]; // the kinds of data it reads; the select lists it for those only
}

const window_fields: MeasurementField[] = [
  { id: "start", label: "Start", unit: "hz" },
  { id: "stop", label: "Stop", unit: "hz" },
];

/** The measurements of layer 2, in their order; a measurement the server does not compute is not listed. */
export const measurements: MeasurementDescriptor[] = [
  { id: "channel_power", label: "Channel power", data: ["spectrum"], fields: window_fields },
  { id: "aclr", label: "ACLR", data: ["spectrum"], fields: window_fields },
  {
    id: "obw",
    label: "OBW",
    data: ["spectrum"],
    fields: [
      { id: "percent", label: "Percent", unit: "percent" },
      { id: "db_down", label: "dB down", unit: "db" },
    ],
  },
  {
    id: "cnr",
    label: "CNR",
    data: ["spectrum"],
    fields: [
      ...window_fields,
      { id: "noise_offset", label: "Noise offset", unit: "hz" },
      { id: "noise_bandwidth", label: "Noise bandwidth", unit: "hz" },
    ],
  },
  {
    id: "harmonics",
    label: "Harmonics",
    data: ["spectrum"],
    fields: [
      { id: "fundamental", label: "Fundamental", unit: "hz", optional: true },
      { id: "count", label: "Count", unit: "" },
      { id: "window", label: "Window", unit: "hz" },
    ],
  },
  {
    id: "toi",
    label: "TOI",
    data: ["spectrum"],
    fields: [
      { id: "tone1", label: "Tone 1", unit: "hz", optional: true },
      { id: "tone2", label: "Tone 2", unit: "hz", optional: true },
      { id: "window", label: "Window", unit: "hz" },
    ],
  },
  {
    id: "peak_table",
    label: "Peak table",
    data: ["spectrum"],
    fields: [
      { id: "peaks", label: "Peaks", unit: "" },
      { id: "threshold", label: "Threshold", unit: "level", optional: true },
    ],
  },
  {
    id: "phase_noise",
    label: "Phase noise",
    data: ["spectrum"],
    fields: [
      { id: "carrier", label: "Carrier", unit: "hz", optional: true },
      { id: "int_start", label: "Jitter from", unit: "hz", optional: true },
      { id: "int_stop", label: "Jitter to", unit: "hz", optional: true },
    ],
  },
  { id: "sem", label: "Emission mask", data: ["spectrum"], fields: window_fields },
  {
    id: "spurious",
    label: "Spurious",
    data: ["spectrum"],
    fields: [
      { id: "carrier", label: "Carrier", unit: "hz", optional: true },
      { id: "exclude", label: "Exclude ±", unit: "hz" },
      { id: "margin", label: "List within", unit: "db" },
      { id: "peaks", label: "Count", unit: "" },
    ],
  },
  {
    id: "cable_loss",
    label: "Cable loss",
    data: ["sparam"],
    fields: [
      ...window_fields,
      { id: "length", label: "Length", unit: "m", optional: true },
    ],
  },
];

/** The zero-span measurements of layer 2, listed only on a zero-span view. */
export const zero_span_measurements: MeasurementDescriptor[] = [
  {
    id: "burst",
    label: "Burst",
    data: ["zero_span"],
    fields: [
      { id: "db", label: "Threshold", unit: "db" },
      { id: "threshold", label: "Level", unit: "level", optional: true },
    ],
  },
  {
    id: "gate",
    label: "Gate",
    data: ["zero_span"],
    fields: [
      { id: "gate_start", label: "Start", unit: "s", optional: true },
      { id: "gate_stop", label: "Stop", unit: "s", optional: true },
    ],
  },
  { id: "am", label: "AM depth", data: ["zero_span"], fields: [] },
];

/**
 * The measurements the Measure chip's select lists for a kind of data.
 *
 * @param kind the stream's data kind
 *
 * @return the descriptors that read such data
 */
export function measurementsFor(kind: DataKind): MeasurementDescriptor[] {
  return [...measurements, ...zero_span_measurements].filter((descriptor) => descriptor.data.includes(kind));
}

/**
 * The settings of a stream that its data cannot answer, as the patch that drops them: a measurement of another kind of
 * data is cleared and a noise marker becomes a fixed one.
 *
 * @param settings the stream's measurement and markers
 * @param kind the stream's data kind
 *
 * @return the patch, or null when everything applies
 */
export function unsuited(
  settings: { measurement?: MeasurementSetting; markers: MarkerSetting[] },
  kind: DataKind,
): { measurement?: MeasurementSetting; markers?: MarkerSetting[] } | null {
  const patch: { measurement?: MeasurementSetting; markers?: MarkerSetting[] } = {};
  const id = settings.measurement?.id;
  if (id !== undefined && !measurementsFor(kind).some((descriptor) => descriptor.id === id)) {
    patch.measurement = undefined;
  }
  if (!applies.noise_marker.includes(kind) && settings.markers.some((marker) => marker.kind === "noise")) {
    patch.markers = settings.markers.map((marker) => (marker.kind === "noise" ? { ...marker, kind: "x" as const } : marker));
  }
  return Object.keys(patch).length === 0 ? null : patch;
}

/**
 * The channel an ACLR or a C/N starts with: the window held from another measurement when the bands beside it fit into
 * the sweep too, else a fifth of the sweep around its middle.
 *
 * @param held the window in use, null for none
 * @param span the sweep
 *
 * @return the channel's edges
 */
export function channelWindow(held: { start: number; stop: number } | null, span: { start: number; stop: number }): { start: number; stop: number } {
  if (held !== null) {
    const width = held.stop - held.start;
    if (width > 0 && held.start - width >= span.start && held.stop + width <= span.stop) {
      return held;
    }
  }
  const centre = (span.start + span.stop) / 2;
  const half = (span.stop - span.start) / 10;
  return { start: centre - half, stop: centre + half };
}

/**
 * The settings a measurement starts with when it is picked: the window from the schema's current one, and the kind's
 * defaults around it.
 *
 * @param id the measurement's id
 * @param start the schema's current start, in the frame's x unit
 * @param stop the schema's current stop
 *
 * @return the measurement settings
 */
export function defaultMeasurement(id: string, start: number, stop: number): MeasurementSetting {
  const width = stop - start;
  switch (id) {
    case "aclr":
      return { id, start, stop, adjacent: [{ offset: width, bandwidth: width }] };
    case "cnr":
      return { id, start, stop, noise_offset: width, noise_bandwidth: width };
    case "harmonics":
      return { id, count: 5, window: 0 };
    case "toi":
      return { id, window: 0 };
    case "peak_table":
      return { id, peaks: 10 };
    case "obw":
      return { id, mode: "percent", percent: 99 };
    case "burst":
      return { id, db: 3 };
    case "gate":
      return { id }; // the gate's gate_start and gate_stop absent: the whole window
    case "am":
      return { id };
    case "phase_noise":
      return { id, sides: "both" };
    case "sem": {
      // A neutral example around the middle of the window, to be edited: no standard's mask.
      const centre = (start + stop) / 2;
      return {
        id,
        start: centre - width / 10,
        stop: centre + width / 10,
        reference: "channel_power",
        segments: [
          { start: 0.12 * width, stop: 0.25 * width, side: "both", dbc: -30 },
          { start: 0.25 * width, stop: 0.45 * width, side: "both", dbc: -40 },
        ],
      };
    }
    case "spurious":
      return { id, ranges: [{ start, stop, limit: -40 }], exclude: width / 20, margin: 6, peaks: 10 };
    default:
      return { id, start, stop };
  }
}

/** An S-parameter format a limit line, a ripple table or a corner row compares and shows in. */
export type SFormat = "logmag" | "phase" | "delay" | "swr" | "mag" | "re" | "im" | "unwrap";

/** The S-parameter formats with their labels and units. */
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

/**
 * The unit of a format, "" for the unitless ones.
 *
 * @param format the format
 *
 * @return its unit
 */
export function sFormatUnit(format: SFormat): string {
  return s_formats.find((candidate) => candidate.id === format)?.unit ?? "";
}

export type LimitKind = "upper" | "lower";
export type LimitInterp = "lin" | "log";

/** One point of a limit line: x in the frame's x unit, y in the line's unit. */
export interface LimitPoint {
  x: number;
  y: number;
}

/** One limit line as `measure.set` takes it. */
export interface LimitSetting {
  id: string;
  name?: string; // the display name
  kind: LimitKind;
  points: LimitPoint[]; // at least 2, the x strictly ascending
  interp?: LimitInterp; // linear in x or in log x, `lin` when unset
  unit: string; // the unit of y: the format's unit on a complex channel, the channel's unit on a real one, `dB` (relative)
  channel?: string; // the channel the line applies to; the trace's channel when unset
  trace_no?: number; // the layer-2 trace the line applies to, 1–6; trace 1 when unset
  relative?: boolean; // the y values are offsets from the reference
  reference?: string; // "ref_level" or a marker's id; a relative line needs one
  format?: SFormat; // the format an absolute line on a complex channel compares in; `logmag` when unset
}

/** One ripple band: f1…f2 in the frame's x unit, max in the table's format's unit. */
export interface RippleBandSetting {
  f1: number;
  f2: number;
  max: number;
}

/** One ripple table as `measure.set` takes it. */
export interface RippleTableSetting {
  id: string; // R1…
  name?: string; // the display name
  trace_no?: number; // the layer-2 trace the table reads, 1–6; trace 1 when unset
  format?: SFormat; // the format the bands measure in; `logmag` when unset
  bands: RippleBandSetting[]; // 1–64
}

/**
 * The name of the next ripple table: R and one more than the highest number in use.
 *
 * @param tables the ripple tables
 *
 * @return the id
 */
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

/**
 * The summary line of a ripple table's section: its trace, format and band count — `T1 · Log mag · 2 bands`.
 *
 * @param table the ripple table
 *
 * @return the summary text
 */
export function rippleSummary(table: RippleTableSetting): string {
  const label = s_formats.find((candidate) => candidate.id === (table.format ?? "logmag"))?.label ?? "Log mag";
  const bands = table.bands.length;
  return [`T${table.trace_no ?? 1}`, label, `${bands} ${bands === 1 ? "band" : "bands"}`].join(" · ");
}

/** The time gate of a stream's time domain: a window in the time domain on the transformed response. */
export interface TimeGateSetting {
  on: boolean; // false: the gate does not apply
  start: number; // the gate's low edge, s
  stop: number; // the gate's high edge, s
  shape: "rect" | "normal" | "wide"; // hard edges, a Kaiser-edged window (β = 6) or a raised-cosine taper beyond each edge
  type: "bandpass" | "notch"; // keeps the interval or removes it
}

/** The time domain of a stream as `measure.set` takes it. */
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

/** The settings of one stream. */
export interface StreamSettings {
  traces: TraceSetting[]; // the layer-2 traces 1–6
  excursion: number;
  markers: MarkerSetting[];
  memory_math?: string; // the memory slot the live trace is divided by; none when unset
  measurement?: MeasurementSetting; // the measurement of the stream; none when unset
  limits?: LimitSetting[]; // the stream's limit lines; none when unset
  ripple?: RippleTableSetting[]; // the stream's ripple tables; none when unset
  smoothing?: number; // the moving average's width in % of the span, 0–100; 0 or unset: off
  time_domain?: TimeDomainSetting; // the time domain transform; unset or mode `off`: off
  delay_aperture?: number; // the group delay aperture's value; 2 by default
  delay_aperture_unit?: "pts" | "hz"; // points either side or a frequency span; `pts` by default
  stop_on_fail?: boolean; // a failing frame stops the device's continuous run
  transducers?: TransducerSetting[]; // the transducer chain applied to the trace; none when unset
  port_extension?: ExtensionSetting; // the port extension of an S-parameter stream; off when unset
  fixtures?: FixtureSetting[]; // the fixtures of an S-parameter stream; none when unset
  spectrum?: SpectrumSetting; // a computed spectrum stream's FFT settings; unset: the defaults
  iq_view?: IqViewSetting; // a computed IQ view stream's capture settings; unset: the defaults
}

/** One capture of the views of IQ, as `measure.set` takes it: span in s, offset and bandwidth in Hz; 0 or unset is the default. */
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

/** How a computed spectrum is taken from its IQ stream, as `measure.set` takes it; rbw 0 or unset is automatic. */
export interface SpectrumSetting {
  rbw?: number;
  window?: "rectangle" | "hann" | "blackman_harris" | "flat_top";
  detector?: "average" | "peak";
}

/** What the port extension removes from one port, as `measure.set` takes it; unset fields are none. */
export interface PortExtensionSetting {
  delay?: number; // s
  loss?: number; // dB at loss_hz, growing with the square root of the frequency
  loss_hz?: number; // Hz, 1e9 when unset
  dc_loss?: number; // dB
  velocity_factor?: number; // of the UI's length field only, 1 when unset
}

/** The port extension of an S-parameter stream as `measure.set` takes it: port 1 and port 2. */
export interface ExtensionSetting {
  on: boolean;
  ports: [PortExtensionSetting, PortExtensionSetting];
}

/** One fixture as `measure.set` takes it: the points are [Hz, then re and im of S11, S21, S12, S22]. */
export interface FixtureSetting {
  name: string;
  port: 1 | 2;
  mode: "deembed" | "embed";
  vna_side: 1 | 2; // the file's port that faces the VNA
  enabled?: boolean; // true when unset
  points: number[][];
}

/**
 * The fixtures with one moved a place earlier among its port's: it then applies before the one it passed.
 *
 * @param fixtures the list
 * @param index the fixture to move
 *
 * @return the new list, the same when the port has none before it
 */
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

/** One transducer factor as `measure.set` takes it: the points are [Hz, dB], ascending in Hz. */
export interface TransducerSetting {
  name: string;
  enabled?: boolean; // true when unset
  kind: TransducerKind;
  points: [number, number][];
}

/**
 * The next factor of the chain: a 0 dB loss across the window, named by the lowest free `T<n>`.
 *
 * @param factors the factors
 * @param from the window's first frequency, Hz
 * @param to its last frequency, Hz
 *
 * @return the factor
 */
export function newTransducer(factors: TransducerSetting[], from: number, to: number): TransducerSetting {
  let number = 1;
  while (factors.some((factor) => factor.name === `T${number}`)) {
    number++;
  }
  const low = Math.max(from, 1); // the table interpolates over log f
  return { name: `T${number}`, enabled: true, kind: "loss", points: [[low, 0], [Math.max(to, low + 1), 0]] };
}

/**
 * Every format of one complex S point, as the readout carries it: a finite number, or the texts `nan`, `inf` and `-inf`
 * for the values no number holds; `delay` in seconds, `unwrap` the unwrapped phase in °.
 */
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

/** One marker readout of the `measure` header. */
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
  trace?: string; // the memory slot the marker is on; the live trace when unset
}

/** One non-blank trace's entry in the `measure` header. */
export interface TraceEntry {
  id: number;
  source: string; // the trace's resolved channel id
  mode: TraceMode;
  average_count: number;
  count: number;
  sweeps: number;
  math_reason?: string; // why the trace's math did not apply to this frame, absent when it did or is off
}

/** One IM3 product and its TOI of a TOI result. */
export interface ToiSide {
  x?: number; // the point the product was read at; absent: outside the span
  power?: number; // the product's level, in the channel's unit
  toi?: number; // the side's third-order intercept, in the channel's unit
  reason: string; // "outside span" when it was not searched, "" otherwise
}

/** One adjacent channel's result of an ACLR measurement. */
export interface AclrBand {
  offset: number;
  bandwidth: number;
  lower_power?: number; // in the channel's unit; absent: the side holds no point
  lower_ratio?: number; // dBc against the main channel
  upper_power?: number;
  upper_ratio?: number; // dBc
}

/** One harmonic of a harmonics result. */
export interface HarmonicEntry {
  n: number;
  x?: number; // the point the level was read at; absent: outside the span
  level?: number; // against the fundamental, dBc
  reason: string; // "outside span" when it was not searched, "" otherwise
}

/** One peak of a peak table result. */
export interface PeakEntry {
  x: number;
  y: number; // in the channel's unit
}

/** One on-period of a burst measurement: the x range at or above the threshold. */
export interface BurstPeriod {
  start: number; // in the frame's x unit (s)
  end: number;
}

/** One 10 % or 90 % point of a burst's rise or fall. */
export interface BurstPoint {
  x: number; // in the frame's x unit (s)
  level: number; // in the channel's unit
}

/** The measurement's result in the `measure` header; the fields each kind fills are named by its id. */
export interface MeasurementReadout {
  id: string;
  value?: number; // the headline result; absent when the frame gives none
  unit: string; // the unit of value: the channel's unit, the frame's x unit (obw), dB (cnr)
  warnings: string[];
  density?: number; // channel_power: the power per Hz; cnr: the noise density, in the unit per Hz
  adjacent?: AclrBand[]; // aclr: one entry per adjacent channel, in the settings' order
  lower?: number; // obw: the lower edge, in the frame's x unit
  upper?: number; // obw: the upper edge
  centre?: number; // obw: the middle of the edges
  offset?: number; // obw: the centre's offset from the span's centre
  carrier?: number; // cnr: the carrier power, in the channel's unit
  noise?: number; // cnr: the noise band's power, in the channel's unit
  cn0?: number; // cnr: C/N0, dB
  fundamental_x?: number; // harmonics: the fundamental's x, in the frame's x unit
  harmonics?: HarmonicEntry[]; // harmonics: one entry per harmonic, n = 2..count in order
  thd_percent?: number; // harmonics: THD in %; absent with no harmonic in the span
  thd_db?: number; // harmonics: THD in dB
  tone1_x?: number; // toi: the first tone's x, in the frame's x unit
  tone1_power?: number; // toi: the first tone's level, in the channel's unit
  tone2_x?: number;
  tone2_power?: number;
  im3_lower?: ToiSide; // toi: the lower product 2·f_low − f_high and its TOI
  im3_upper?: ToiSide; // toi: the upper product 2·f_high − f_low and its TOI
  peaks?: PeakEntry[]; // peak_table: the peaks, highest first
  off_level?: number; // burst: the off level, in the channel's unit
  threshold?: number; // burst: the on/off threshold level used, in the channel's unit
  rise_time?: number; // burst: the first burst's rise time, s
  fall_time?: number; // burst: the first burst's fall time, s
  width?: number; // burst: the first burst's width, s
  period?: number; // burst: the burst period, s; needs two bursts
  frequency?: number; // burst: the repetition frequency, Hz; am: the modulation frequency, Hz
  duty_cycle?: number; // burst: the duty cycle, %; needs two bursts
  on_periods?: BurstPeriod[]; // burst: the on-periods, in time order
  rise_points?: BurstPoint[]; // burst: the first burst's rise 10 % and 90 % points
  fall_points?: BurstPoint[]; // burst: the first burst's fall 90 % and 10 % points
  peak?: number; // gate: the highest level inside the gate, in the channel's unit
  min?: number; // gate: the lowest level inside the gate, in the channel's unit
  vmax?: number; // am: the envelope's highest level, in the channel's unit
  vmin?: number; // am: the envelope's lowest level, in the channel's unit
  start_loss?: number; // cable_loss: the one-way loss at the window's first point, dB
  stop_loss?: number; // cable_loss: the one-way loss at the window's last point, dB
  per_metre?: number; // cable_loss: the mean loss per metre, dB/m; absent without a length
  noise_points?: { offset: number; level?: number; at_most: boolean; reason: string; limit?: number; margin?: number; passed?: boolean }[]; // phase_noise: dBc/Hz per offset
  worst_margin?: number; // phase_noise: the smallest margin along the limit line, dB
  worst_offset?: number; // phase_noise: the offset it is at
  curve?: PeakEntry[]; // phase_noise: L(f), x the offset
  int_start?: number; // phase_noise: the offsets the jitter was integrated between
  int_stop?: number;
  jitter_deg?: number;
  jitter_s?: number;
  jitter_at_most?: boolean;
  segments?: { x?: number; level?: number; limit?: number; margin?: number; passed?: boolean; reason: string }[]; // sem
  spurs?: { x: number; level: number; limit: number; margin: number; range: number; harmonic: number }[]; // spurious
  found?: number; // spurious: how many there are
  passed?: boolean; // phase_noise, sem, spurious: the verdict; absent: none
}

/** One row of the measurement's result table in the Measure chip: its text carries the unit. */
export interface MeasurementRow {
  label: string;
  value: string;
}

/**
 * A number as the result table shows it: a level by the one rule of the read-outs, `%` with 3 significant digits, any
 * other unit with the prefix that keeps the mantissa in 1..999.
 */
function quantity(value: number, unit: string): string {
  return unit === "%" ? `${numberText(Number(value.toPrecision(3)))} %` : unit.toLowerCase().includes("db") ? levelText(value, unit) : siText(value, unit);
}

/** An x value as the result table shows it, with the decimals the point spacing carries where it is given. */
function siText(value: number, unit: string, step = 0): string {
  return readoutText(value, unit, step);
}

/** The leakage of an ACLR's worst side in dBc, undefined while no side is in the sweep; the channel's own power is a row. */
function worstRatio(readout: MeasurementReadout): number | undefined {
  const ratios = (readout.adjacent ?? []).flatMap((band) => [band.lower_ratio, band.upper_ratio]).filter((ratio) => ratio !== undefined);
  return ratios.length === 0 ? undefined : Math.max(...ratios);
}

/**
 * The headline value of the Measure chip's result table: an x-unit value (the OBW) in the SI form of the table's
 * rows, a level in the table's level form.
 *
 * @param readout the frame's measurement result, or null when the frame carries none
 *
 * @return the text, an em dash when there is no value
 */
export function measurementValue(readout: MeasurementReadout | null, step = 0): string {
  if (readout?.id === "aclr") {
    const worst = worstRatio(readout);
    return worst === undefined ? "—" : quantity(worst, "dBc");
  }
  if (readout === null || readout.value === undefined) {
    return "—";
  }
  return readout.unit === "Hz" || readout.unit === "s" ? siText(readout.value, readout.unit, step) : quantity(readout.value, readout.unit);
}

/**
 * The rows of the measurement's result table: one row per result field of the kind, the headline value itself staying
 * in the chip's value row.
 *
 * @param readout the frame's measurement result, or null when the frame carries none
 * @param xUnit the frame's x unit, for the x values
 * @param levelUnit the frame's channel unit, for the CNR's carrier, noise and density
 * @param step the distance of two points of the trace, 0 when unknown
 *
 * @return the rows, empty when there is no result
 */
export function measurementRows(readout: MeasurementReadout | null, xUnit: string, levelUnit: string, step = 0): MeasurementRow[] {
  if (readout === null) {
    return [];
  }
  const rows: MeasurementRow[] = [];
  switch (readout.id) {
    case "channel_power": {
      if (readout.density !== undefined) {
        rows.push({ label: "Density", value: quantity(readout.density, `${readout.unit}/Hz`) });
      }
      break;
    }
    case "aclr": {
      if (readout.value !== undefined) {
        rows.push({ label: "Channel power", value: quantity(readout.value, readout.unit) });
      }
      (readout.adjacent ?? []).forEach((band, index) => {
        const name = `A${index + 1}`;
        for (const [side, power, ratio] of [
          ["lower", band.lower_power, band.lower_ratio],
          ["upper", band.upper_power, band.upper_ratio],
        ] as const) {
          rows.push({ label: `${name} ${side}`, value: power === undefined ? "outside the span" : quantity(power, readout.unit) });
          if (power !== undefined && ratio !== undefined) {
            rows.push({ label: `${name} ${side} rel`, value: quantity(ratio, "dBc") });
          }
        }
      });
      break;
    }
    case "obw": {
      for (const [label, value] of [
        ["Lower", readout.lower],
        ["Upper", readout.upper],
        ["Center", readout.centre],
        ["Center offset", readout.offset],
      ] as const) {
        if (value !== undefined) {
          rows.push({ label, value: siText(value, xUnit, step) });
        }
      }
      break;
    }
    case "cnr": {
      if (readout.carrier !== undefined) {
        rows.push({ label: "Carrier", value: quantity(readout.carrier, levelUnit) });
      }
      if (readout.noise !== undefined) {
        rows.push({ label: "Noise power", value: quantity(readout.noise, levelUnit) });
      }
      if (readout.density !== undefined) {
        rows.push({ label: "Noise density", value: quantity(readout.density, `${levelUnit}/Hz`) });
      }
      if (readout.cn0 !== undefined) {
        rows.push({ label: "C/N0", value: quantity(readout.cn0, "dB") });
      }
      break;
    }
    case "harmonics": {
      if (readout.fundamental_x !== undefined) {
        rows.push({ label: "f0", value: siText(readout.fundamental_x, xUnit, step) });
      }
      for (const harmonic of readout.harmonics ?? []) {
        if (harmonic.x !== undefined && harmonic.level !== undefined) {
          rows.push({ label: `H${harmonic.n}`, value: siText(harmonic.x, xUnit, step) }, { label: `H${harmonic.n} level`, value: quantity(harmonic.level, "dBc") });
        } else {
          rows.push({ label: `H${harmonic.n}`, value: harmonic.reason });
        }
      }
      if (readout.thd_percent !== undefined) {
        rows.push({ label: "THD", value: quantity(readout.thd_percent, "%") });
      }
      if (readout.thd_db !== undefined) {
        rows.push({ label: "THD", value: quantity(readout.thd_db, "dB") });
      }
      break;
    }
    case "toi": {
      for (const [label, x, power] of [
        ["Tone 1", readout.tone1_x, readout.tone1_power],
        ["Tone 2", readout.tone2_x, readout.tone2_power],
      ] as const) {
        if (x !== undefined && power !== undefined) {
          rows.push({ label, value: siText(x, xUnit, step) }, { label: `${label} level`, value: quantity(power, readout.unit) });
        }
      }
      for (const [label, side] of [
        ["lower", readout.im3_lower],
        ["upper", readout.im3_upper],
      ] as const) {
        if (side === undefined) {
          continue;
        }
        if (side.x !== undefined && side.power !== undefined) {
          rows.push({ label: `IM3 ${label}`, value: siText(side.x, xUnit, step) }, { label: `IM3 ${label} lvl`, value: quantity(side.power, readout.unit) });
        } else {
          rows.push({ label: `IM3 ${label}`, value: side.reason });
        }
        if (side.toi !== undefined) {
          rows.push({ label: `TOI ${label}`, value: quantity(side.toi, readout.unit) });
        }
      }
      break;
    }
    case "peak_table": {
      (readout.peaks ?? []).forEach((peak, index) => {
        rows.push({ label: `P${index + 1}`, value: siText(peak.x, xUnit, step) }, { label: `P${index + 1} level`, value: quantity(peak.y, readout.unit) });
      });
      break;
    }
    case "burst": {
      if (readout.threshold !== undefined) {
        rows.push({ label: "Threshold", value: quantity(readout.threshold, readout.unit) });
      }
      if (readout.off_level !== undefined) {
        rows.push({ label: "Off level", value: quantity(readout.off_level, readout.unit) });
      }
      for (const [label, value] of [
        ["Rise", readout.rise_time],
        ["Fall", readout.fall_time],
        ["Width", readout.width],
        ["Period", readout.period],
      ] as const) {
        if (value !== undefined) {
          rows.push({ label, value: siText(value, xUnit, step) });
        }
      }
      if (readout.frequency !== undefined) {
        rows.push({ label: "Rep. frequency", value: siText(readout.frequency, "Hz") });
      }
      if (readout.duty_cycle !== undefined) {
        rows.push({ label: "Duty cycle", value: quantity(readout.duty_cycle, "%") });
      }
      break;
    }
    case "gate": {
      if (readout.peak !== undefined) {
        rows.push({ label: "Peak", value: quantity(readout.peak, readout.unit) });
      }
      if (readout.min !== undefined) {
        rows.push({ label: "Min", value: quantity(readout.min, readout.unit) });
      }
      break;
    }
    case "am": {
      if (readout.frequency !== undefined) {
        rows.push({ label: "Modulation frequency", value: siText(readout.frequency, "Hz") });
      }
      if (readout.vmax !== undefined) {
        rows.push({ label: "Vmax", value: quantity(readout.vmax, levelUnit) });
      }
      if (readout.vmin !== undefined) {
        rows.push({ label: "Vmin", value: quantity(readout.vmin, levelUnit) });
      }
      break;
    }
    case "phase_noise": {
      if (limited(readout)) {
        rows.push({ label: "Verdict", value: verdictText(readout.passed) });
        if (readout.worst_margin !== undefined && readout.worst_offset !== undefined) {
          rows.push({ label: "Worst margin", value: worstText(readout.worst_margin, readout.worst_offset) });
        }
      }
      if (readout.fundamental_x !== undefined && readout.carrier !== undefined) {
        rows.push({ label: "Carrier", value: siText(readout.fundamental_x, xUnit, step) }, { label: "Carrier level", value: quantity(readout.carrier, levelUnit) });
      }
      if (readout.jitter_deg !== undefined && readout.int_start !== undefined && readout.int_stop !== undefined) {
        const most = readout.jitter_at_most === true ? "≤ " : "";
        const time = readout.jitter_s === undefined ? "" : `, ${siText(Number(readout.jitter_s.toPrecision(3)), "s")}`;
        rows.push(
          { label: "RMS jitter", value: `${most}${numberText(Number(readout.jitter_deg.toPrecision(3)))}°${time}` },
          { label: "Integrated", value: `${siText(readout.int_start, "Hz")} … ${siText(readout.int_stop, "Hz")}` },
        );
      }
      break;
    }
    case "sem": {
      rows.push({ label: "Verdict", value: verdictText(readout.passed) });
      if (readout.carrier !== undefined) {
        rows.push({ label: "Reference", value: quantity(readout.carrier, levelUnit) });
      }
      break;
    }
    case "spurious": {
      rows.push({ label: "Verdict", value: verdictText(readout.passed) }, { label: "Found", value: String(readout.found ?? 0) });
      (readout.spurs ?? []).forEach((spur, index) => {
        const harmonic = spur.harmonic === 0 ? "" : ` H${spur.harmonic}`;
        rows.push(
          { label: `${index + 1}${harmonic}`, value: `${siText(spur.x, xUnit, step)}, ${quantity(spur.level, levelUnit)}` },
          { label: `${index + 1} margin`, value: quantity(spur.margin, "dB") },
        );
      });
      break;
    }
    case "cable_loss": {
      if (readout.start_loss !== undefined) {
        rows.push({ label: "Loss at start", value: quantity(readout.start_loss, "dB") });
      }
      if (readout.stop_loss !== undefined) {
        rows.push({ label: "Loss at stop", value: quantity(readout.stop_loss, "dB") });
      }
      if (readout.per_metre !== undefined) {
        rows.push({ label: "Loss per metre", value: quantity(readout.per_metre, "dB/m") });
      }
      break;
    }
  }
  return rows;
}

/** One line of the panel's limits: a mask segment, a spurious range or a phase noise offset. */
export interface LimitLineRow {
  name: string; // the segment's or range's place, or the offset
  value: string; // the limit, or L at the offset
  margin: string; // the worst margin, or why there is none
  verdict: "PASS" | "FAIL" | "";
  worst: number; // the margin in dB the lines are ordered by; Infinity without one
}

/** Two x values as one range, the unit said once where both share it. */
function rangeText(from: number, to: number, unit: string): string {
  const [low, high] = [siText(from, unit), siText(to, unit)];
  const [number, prefix] = low.split(" ");
  return `${prefix === high.split(" ")[1] || from === 0 ? number : low}–${high}`;
}

/** A level limit in the panel's short form: no decimals it does not have. */
function limitText(value: number, unit: string): string {
  return `${numberText(value)} ${unit}`;
}

/**
 * The lines under a mask, a spurious search or phase noise: the mask's segments and the ranges worst first, the offsets
 * in their order.
 *
 * @param readout the frame's measurement result, or null when the frame carries none
 * @param setting the measurement's settings
 * @param xUnit the frame's x unit
 * @param levelUnit the frame's channel unit
 *
 * @return the lines
 */
export function limitLines(readout: MeasurementReadout | null, setting: MeasurementSetting, xUnit: string, levelUnit: string): LimitLineRow[] {
  const result = readout?.id === setting.id ? readout : null;
  if (setting.id === "phase_noise") {
    return (result?.noise_points ?? []).map((point) => ({
      name: siText(point.offset, "Hz"),
      value: point.level === undefined ? point.reason : `${point.at_most ? "≤ " : ""}${quantity(point.level, "dBc/Hz")}`,
      margin: point.limit === undefined ? "" : point.passed === undefined ? "no verdict" : `${point.at_most ? "≥ " : ""}${quantity(point.margin!, "dB")}`,
      verdict: point.passed === undefined ? "" : point.passed ? "PASS" : "FAIL",
      worst: Infinity,
    }));
  }
  const margined = (margin: number): { margin: string; verdict: "PASS" | "FAIL"; worst: number } => ({
    margin: `margin ${quantity(margin, "dB")}`,
    verdict: margin < 0 ? "FAIL" : "PASS",
    worst: margin,
  });
  const none = (margin: string): { margin: string; verdict: ""; worst: number } => ({ margin, verdict: "", worst: Infinity });
  let lines: LimitLineRow[] = [];
  if (setting.id === "sem") {
    lines = (setting.segments ?? []).map((segment, index) => {
      const read = result?.segments?.[index];
      const limits = [
        segment.dbc === undefined ? "" : limitText(segment.dbc, "dBc"),
        segment.dbm === undefined ? "" : limitText(segment.dbm, levelUnit),
      ].filter((text) => text !== "");
      return {
        name: `${segment.side === "lower" ? "−" : segment.side === "upper" ? "+" : "±"}${rangeText(segment.start, segment.stop, xUnit)}`,
        value: limits.join(", "),
        ...(read?.margin === undefined ? none(read?.reason ?? "") : margined(read.margin)),
      };
    });
  } else if (setting.id === "spurious") {
    // the spurs come worst first and only so many of them: a range without one says so only when all are listed
    const listed = result?.spurs ?? [];
    const all = listed.length === (result?.found ?? 0);
    lines = (setting.ranges ?? []).map((range, index) => {
      const margins = listed.filter((spur) => spur.range === index + 1).map((spur) => spur.margin);
      const outside = result?.warnings.find((warning) => warning.startsWith(`range ${index + 1} is `));
      // where ranges overlap a spur counts for the first of them alone, so the others cannot claim a pass
      const elsewhere = listed.find((spur) => spur.range !== index + 1 && spur.x >= range.start && spur.x <= range.stop);
      let verdict;
      if (margins.length > 0) {
        verdict = margined(Math.min(...margins));
      } else if (elsewhere !== undefined) {
        verdict = none(`see range ${elsewhere.range}`);
      } else if (result === null) {
        verdict = none("");
      } else if (outside !== undefined || !all) {
        verdict = none(outside?.replace(/^range \d+ is /, "") ?? "not listed");
      } else {
        verdict = { margin: `margin > ${quantity(setting.margin ?? 6, "dB")}`, verdict: "PASS" as const, worst: Number.MAX_VALUE };
      }
      return { name: rangeText(range.start, range.stop, xUnit), value: limitText(range.limit, levelUnit), ...verdict };
    });
  }
  return lines.sort((a, b) => (a.worst === b.worst ? 0 : a.worst - b.worst));
}

/** Whether any offset of a phase noise result has a limit. */
function limited(readout: MeasurementReadout): boolean {
  return (readout.noise_points ?? []).some((point) => point.limit !== undefined);
}

/** The worst margin and where it is; the offsets of the curve are no round numbers. */
function worstText(margin: number, offset: number): string {
  return `${quantity(margin, "dB")} at ${siText(Number(offset.toPrecision(3)), "Hz")}`;
}

/** The words of a verdict. */
function verdictText(passed: boolean | undefined): string {
  return passed === undefined ? "no verdict" : passed ? "pass" : "FAIL";
}

/** The readout corner's measurement line: the headline value, or the warnings without one. */
export interface MeasurementHeadline {
  label: string;
  value: string;
  unit: string;
  warnings: string; // the warnings joined with "; ", "" when none
  verdict?: { text: string; fail: boolean }; // phase_noise with limits: PASS or FAIL and the worst margin
}

/** The corner's label of each measurement kind. */
const headline_labels: Record<string, string> = {
  channel_power: "Channel power",
  aclr: "ACLR",
  obw: "OBW",
  cnr: "C/N",
  harmonics: "Harmonics",
  toi: "TOI",
  peak_table: "Peaks",
  burst: "Burst",
  gate: "Gate",
  am: "AM depth",
  cable_loss: "Cable loss",
  phase_noise: "Phase noise",
  sem: "Mask margin",
  spurious: "Spur margin",
};

/**
 * The readout corner's line of a measurement result.
 *
 * @param readout the frame's measurement result, or null when the frame carries none
 *
 * @return the line, or null
 */
export function measurementHeadline(readout: MeasurementReadout | null, step = 0): MeasurementHeadline | null {
  if (readout === null) {
    return null;
  }
  if (readout.id === "aclr") {
    const worst = worstRatio(readout);
    return { label: "ACLR", value: worst === undefined ? "" : levelNumber(worst, "dBc"), unit: worst === undefined ? "" : "dBc", warnings: readout.warnings.join("; ") };
  }
  // An x-unit value reads in the SI unit that keeps the mantissa short; a level by the one rule of the read-outs.
  const parts = readout.value !== undefined && (readout.unit === "Hz" || readout.unit === "s") ? readoutParts(readout.value, readout.unit, step) : null;
  return {
    label: headline_labels[readout.id] ?? readout.id,
    value: readout.value === undefined ? (readout.id === "spurious" && readout.passed === true ? "no spurs" : "") : parts === null ? levelNumber(readout.value, readout.unit) : parts.mantissa,
    unit: readout.value === undefined ? "" : parts === null ? readout.unit : parts.unit,
    warnings: readout.warnings.join("; "),
    ...(limited(readout) ? { verdict: verdictLine(readout) } : {}),
  };
}

function verdictLine(readout: MeasurementReadout): { text: string; fail: boolean } {
  const word = readout.passed === undefined ? "no verdict" : readout.passed ? "PASS" : "FAIL";
  const worst = readout.worst_margin === undefined || readout.worst_offset === undefined ? "" : `, ${worstText(readout.worst_margin, readout.worst_offset)}`;
  return { text: `${word}${worst}`, fail: readout.passed === false };
}

/**
 * The measurement's geometry on the plot: shaded bands, vertical and horizontal lines and labelled marks, the x in the
 * frame's x unit.
 */
export interface MeasurementArt {
  bands: { from: number; to: number }[];
  lines: { x: number }[];
  hlines?: { y: number; dashed?: boolean }[];
  segments?: { from: number; to: number; y: number; y2?: number; dashed?: boolean; label?: string }[]; // the limits of a mask, a spurious range or phase noise; y2: the level at `to` of a sloped one
  marks: { x: number; y: number; label: string }[];
}

/**
 * The limit line of L(f) on a log offset axis: straight pieces between neighbouring limited offsets (the strictest limit
 * of a repeated one), no extrapolation; a single limited offset is a short level piece around it.
 */
export function noiseLimitLine(points: MeasurementReadout["noise_points"]): NonNullable<MeasurementArt["segments"]> {
  const limits = new Map<number, number>();
  for (const { offset, limit } of points ?? []) {
    if (limit !== undefined) {
      limits.set(offset, Math.min(limit, limits.get(offset) ?? Infinity));
    }
  }
  const sorted = [...limits].sort((a, b) => a[0] - b[0]);
  const pieces =
    sorted.length === 1
      ? [{ from: sorted[0][0] / 1.25, to: sorted[0][0] * 1.25, y: sorted[0][1], y2: sorted[0][1] }]
      : sorted.slice(1).map(([to, y2], at) => ({ from: sorted[at][0], to, y: sorted[at][1], y2 }));
  return pieces.map((piece, at) => ({ ...piece, dashed: true, ...(at === pieces.length - 1 ? { label: "Limit" } : {}) }));
}

/**
 * A level `dbc` dB above a base level, in the unit the plot draws in: the sum on a dB scale, the power or the
 * voltage ratio on the linear scales.
 */
function atLevel(base: number, dbC: number, unit: string): number {
  if (unit.startsWith("dB")) {
    return base + dbC;
  }
  return unit === "V" ? base * Math.pow(10, dbC / 20) : base * Math.pow(10, dbC / 10);
}

/**
 * The geometry a measurement draws beside the trace: the channel bands of channel power, ACLR and CNR, the OBW edges as
 * lines, and the fundamental, the harmonics in the span, the tones, the IM3 products in the span and the peaks as
 * labelled marks. The zero-span kinds draw the burst's threshold line, on-periods and rise and fall points, the gate's
 * edges and span and the AM's Vmax and Vmin lines. The browser draws the geometry; the numbers are the server's.
 *
 * @param readout the frame's measurement result, or null when the frame carries none
 * @param setting the stream's measurement settings, or undefined when none is set
 * @param frame_start the frame's low x, for a gate edge that is absent
 * @param frame_stop the frame's high x, for a gate edge that is absent
 *
 * @return the geometry, or null when there is no measurement
 */
export function measurementArt(
  readout: MeasurementReadout | null,
  setting: MeasurementSetting | undefined,
  frame_start?: number,
  frame_stop?: number,
): MeasurementArt | null {
  if (readout === null || setting === undefined) {
    return null;
  }
  const art: MeasurementArt = { bands: [], lines: [], marks: [] };
  const start = setting.start ?? 0;
  const stop = setting.stop ?? 0;
  switch (setting.id) {
    case "channel_power": {
      art.bands.push({ from: start, to: stop });
      break;
    }
    case "aclr": {
      const centre = (start + stop) / 2;
      art.bands.push({ from: start, to: stop });
      for (const band of setting.adjacent ?? []) {
        art.bands.push({ from: centre - band.offset - band.bandwidth / 2, to: centre - band.offset + band.bandwidth / 2 });
        art.bands.push({ from: centre + band.offset - band.bandwidth / 2, to: centre + band.offset + band.bandwidth / 2 });
      }
      break;
    }
    case "obw": {
      if (readout.lower !== undefined) {
        art.lines.push({ x: readout.lower });
      }
      if (readout.upper !== undefined) {
        art.lines.push({ x: readout.upper });
      }
      break;
    }
    case "cnr": {
      art.bands.push({ from: start, to: stop });
      const centre = (start + stop) / 2 + (setting.noise_offset ?? 0);
      const width = setting.noise_bandwidth ?? 0;
      art.bands.push({ from: centre - width / 2, to: centre + width / 2 });
      break;
    }
    case "harmonics": {
      if (readout.fundamental_x !== undefined && readout.value !== undefined) {
        art.marks.push({ x: readout.fundamental_x, y: readout.value, label: "f0" });
      }
      for (const harmonic of readout.harmonics ?? []) {
        if (harmonic.x !== undefined && harmonic.level !== undefined && readout.value !== undefined) {
          art.marks.push({ x: harmonic.x, y: atLevel(readout.value, harmonic.level, readout.unit), label: `H${harmonic.n}` });
        }
      }
      break;
    }
    case "toi": {
      for (const [label, x, power] of [
        ["f1", readout.tone1_x, readout.tone1_power],
        ["f2", readout.tone2_x, readout.tone2_power],
      ] as const) {
        if (x !== undefined && power !== undefined) {
          art.marks.push({ x, y: power, label });
        }
      }
      for (const side of [readout.im3_lower, readout.im3_upper]) {
        if (side !== undefined && side.x !== undefined && side.power !== undefined) {
          art.marks.push({ x: side.x, y: side.power, label: "IM3" });
        }
      }
      break;
    }
    case "peak_table": {
      (readout.peaks ?? []).forEach((peak, index) => {
        art.marks.push({ x: peak.x, y: peak.y, label: `P${index + 1}` });
      });
      break;
    }
    case "phase_noise": {
      const carrier = readout.fundamental_x;
      if (carrier !== undefined) {
        art.lines.push({ x: carrier });
        for (const point of readout.noise_points ?? []) {
          if (point.level !== undefined) {
            art.lines.push({ x: carrier - point.offset }, { x: carrier + point.offset });
          }
        }
      }
      break;
    }
    case "sem": {
      art.bands.push({ from: start, to: stop });
      const centre = readout.fundamental_x ?? (start + stop) / 2;
      art.segments = (setting.segments ?? []).flatMap((segment, index) => {
        const y = readout.segments?.[index]?.limit;
        if (y === undefined) {
          return [];
        }
        const upper = segment.side === "lower" ? [] : [{ from: centre + segment.start, to: centre + segment.stop, y }];
        const lower = segment.side === "upper" ? [] : [{ from: centre - segment.stop, to: centre - segment.start, y }];
        return [...lower, ...upper];
      });
      break;
    }
    case "spurious": {
      art.segments = (setting.ranges ?? []).map((range) => ({ from: range.start, to: range.stop, y: range.limit }));
      (readout.spurs ?? []).forEach((spur, index) => {
        art.marks.push({ x: spur.x, y: spur.level, label: spur.harmonic === 0 ? String(index + 1) : `H${spur.harmonic}` });
      });
      break;
    }
    case "burst": {
      if (readout.threshold !== undefined) {
        art.hlines = [{ y: readout.threshold, dashed: true }];
      }
      for (const period of readout.on_periods ?? []) {
        art.bands.push({ from: period.start, to: period.end });
      }
      for (const point of [...(readout.rise_points ?? []), ...(readout.fall_points ?? [])]) {
        art.marks.push({ x: point.x, y: point.level, label: "" });
      }
      break;
    }
    case "gate": {
      const from = setting.gate_start ?? frame_start;
      const to = setting.gate_stop ?? frame_stop;
      if (from !== undefined && to !== undefined) {
        art.lines.push({ x: from }, { x: to });
        art.bands.push({ from, to });
      }
      break;
    }
    case "am": {
      const lines: { y: number; dashed?: boolean }[] = [];
      if (readout.vmax !== undefined) {
        lines.push({ y: readout.vmax });
      }
      if (readout.vmin !== undefined) {
        lines.push({ y: readout.vmin });
      }
      if (lines.length > 0) {
        art.hlines = lines;
      }
      break;
    }
  }
  return art;
}

/** One limit line's entry in the `measure` header's `limits`. */
export interface LimitEntry {
  id: string;
  name: string;
  passed?: boolean; // absent when the line was skipped, carrying the reason
  worst_margin?: number | string; // the smallest margin; `inf`, `-inf` and `nan` for the values no number holds
  worst_x?: number;
  ranges?: [number, number][];
  unit?: string; // the unit the margins are in
  reason: string; // why the line was skipped, "" when it was evaluated
}

/**
 * Where a failing line fails, in the plot's x unit, or undefined for a line without failing ranges.
 *
 * @param entry the line's result
 * @param unit the plot's x unit
 */
export function failingOf(entry: LimitEntry | undefined, unit: string): { ranges: [number, number][]; worst: number | null } | undefined {
  if (entry?.passed !== false || entry.ranges === undefined) {
    return undefined;
  }
  return {
    ranges: entry.ranges.map(([from, to]): [number, number] => [plotX(from, unit), plotX(to, unit)]),
    worst: entry.worst_x === undefined ? null : plotX(entry.worst_x, unit),
  };
}

/**
 * A limit line's points with one more where it shows: a tenth of the window after the last point, up to the window's
 * end; for a line that already reaches the end, the middle of its last segment.
 *
 * @param points the line's points, x ascending
 * @param from the window's first x
 * @param to the window's last x
 *
 * @return the points, x ascending
 */
export function addLimitPoint(points: LimitPoint[], from: number, to: number): LimitPoint[] {
  const last = points[points.length - 1];
  if (last.x < to) {
    return [...points, { x: Math.min(to, last.x + (to - from) / 10), y: last.y }];
  }
  const before = points[points.length - 2] ?? { x: from, y: last.y };
  return [...points.slice(0, -1), { x: (before.x + last.x) / 2, y: (before.y + last.y) / 2 }, last];
}

/** The limit lines' result in the `measure` header. */
export interface LimitsReport {
  passed?: boolean; // absent: a line was skipped and none failed
  lines: LimitEntry[];
}

/** One band's result of a ripple table. */
export interface RippleBandResult {
  f1: number;
  f2: number;
  max: number;
  passed: boolean;
  reason: string; // why the band holds no point, "" otherwise
  measured?: number | string; // the peak-to-peak in the table's unit, absent without a point; `inf` for an infinite one
}

/** One ripple table's result in the `measure` header. */
export interface RippleTableResult {
  id: string;
  name: string;
  reason: string; // why the table was skipped, "" when it was evaluated
  passed?: boolean; // absent when the table was skipped
  unit?: string; // the unit the measured ripples are in
  bands?: RippleBandResult[];
}

/** The ripple tables' result in the `measure` header. */
export interface RippleReport {
  passed?: boolean; // absent: a table was skipped and none failed
  tables: RippleTableResult[];
}

/** One distance-to-fault of a reflection channel's band-pass transform. */
export interface TimeDomainFault {
  distance: number; // m
  level_db: number; // dB re full reflection
}

/** The speed of light in vacuum, m/s (the exact SI value), for the time domain's distance. */
export const speed_of_light = 299792458;

/**
 * The seconds a distance along a cable covers: a reflection's round trip 2·d/(vf·c) or a transmission's one-way
 * d/(vf·c). The time domain's settings are typed in metres only here; the server always gets seconds.
 *
 * @param distance the distance in m
 * @param velocityFactor the cable's velocity factor, 0 < vf ≤ 1
 * @param reflection whether the distance is a reflection's round trip (the default) or a transmission's one-way delay
 *
 * @return the seconds
 */
export function secondsOfDistance(distance: number, velocityFactor: number, reflection = true): number {
  return (distance / (velocityFactor * speed_of_light)) * (reflection ? 2 : 1);
}

/**
 * The distance a number of seconds covers, the inverse of `secondsOfDistance`.
 *
 * @param seconds the seconds
 * @param velocityFactor the cable's velocity factor, 0 < vf ≤ 1
 * @param reflection whether the distance is a reflection's round trip (the default) or a transmission's one-way delay
 *
 * @return the distance in m
 */
export function distanceOfSeconds(seconds: number, velocityFactor: number, reflection = true): number {
  return (seconds * velocityFactor * speed_of_light) / (reflection ? 2 : 1);
}

/** The time domain's result in the `measure` header; a non-finite number reads `"nan"`. */
export interface TimeDomainReadout {
  mode: string; // the mode that produced it
  reason: string; // why the transform refused, "" when it computed
  warnings: string[]; // the reasons it carried, e.g. a NaN point treated as 0
  time: (number | string)[]; // the time grid, s, one per output point
  distance: Record<string, (number | string)[]>; // the distance grid in m, keyed `reflection` and `transmission`
  channels: Record<string, (number | string)[]>; // one response array per complex channel id
  faults: Record<string, TimeDomainFault[]>; // the distance-to-fault list per reflection channel
}

/** The `measure` field of a processed frame's header. */
export interface MeasureHeader {
  traces: TraceEntry[]; // one per non-blank trace, in trace-number order — the frame's per-trace channels
  trace_mode?: TraceMode; // the mirror of the lowest-numbered entry, absent when it has none
  average_count?: number;
  count?: number;
  sweeps?: number;
  device_trace_mode?: string;
  markers: Readout[];
  memory_math?: { slot: string; reason: string } | null;
  measurement?: MeasurementReadout | null;
  limits?: LimitsReport | null;
  ripple?: RippleReport | null;
  delay?: Record<string, (number | string)[]> | null; // the group delay of every complex channel, in seconds
  unwrap?: Record<string, (number | string)[]> | null; // the unwrapped phase of every complex channel, in °
  time_domain?: TimeDomainReadout | null; // the time domain's result, present only when the mode is other than `off`
  time_gate?: { start: number; stop: number } | null; // the gate's interval in s, present only when the gate is on
  transducers?: { factors: { name: string; kind: TransducerKind }[]; revision?: number; warnings: string[] } | null; // present while the chain applies
  deembed?: { warnings: string[] } | null; // present while the port extension or a fixture is on
}

/**
 * The time domain view's notice: the transform's reason, for the view's empty-state text, and its warnings, for the
 * readout corner; empty when the header carries no time domain result.
 *
 * @param header the frame's measure header, or null
 *
 * @return the reason and the warnings
 */
export function timeDomainNotice(header: MeasureHeader | null | undefined): { reason: string; warnings: string[] } {
  return { reason: header?.time_domain?.reason ?? "", warnings: header?.time_domain?.warnings ?? [] };
}

/** The memory slots, in their order. */
export const memory_slots = ["MEM1", "MEM2", "MEM3", "MEM4"] as const;

/** The six layer-2 traces, in their order. */
export const trace_ids = [1, 2, 3, 4, 5, 6] as const;

export const trace_modes: { id: TraceMode; label: string }[] = [
  { id: "clear_write", label: "Clear/write" },
  { id: "average", label: "Average" },
  { id: "max_hold", label: "Max hold" },
  { id: "min_hold", label: "Min hold" },
  { id: "view", label: "View" },
  { id: "blank", label: "Blank" },
];

/**
 * The trace list with a new server trace at the lowest free number, and that number: the free number's blank
 * placeholder is replaced, never appended to, so no id goes out twice.
 *
 * @param traces the effective traces
 * @param reserved the numbers of the device's traces that are off, used only when no other is free
 *
 * @return the new list and its new trace's number, or null when the stream holds all six
 */
export function addServerTraceAt(traces: TraceSetting[], reserved: number[] = []): { traces: TraceSetting[]; id: number } | null {
  const used = new Set(traces.filter((trace) => trace.mode !== "blank").map((trace) => trace.id));
  const free = [1, 2, 3, 4, 5, 6].filter((candidate) => !used.has(candidate));
  const id = free.find((candidate) => !reserved.includes(candidate)) ?? free[0];
  if (id === undefined) {
    return null;
  }
  return { id, traces: traces.map((trace) => (trace.id === id ? { id, source: "", mode: "clear_write" as const, count: 10, math: "" } : trace)) };
}

/**
 * The trace numbers the tile draws: the non-blank ones minus the hidden.
 *
 * @param traces the settings' traces
 * @param hidden the traces the user switched off
 *
 * @return the shown trace numbers, in trace order
 */
export function shownTraces(traces: TraceSetting[], hidden: number[]): number[] {
  return traces.filter((trace) => trace.mode !== "blank" && !hidden.includes(trace.id)).map((trace) => trace.id);
}

/**
 * The active marker: the one the user picked while it exists, otherwise the newest.
 *
 * @param markers the markers
 * @param picked the id the user picked, or ""
 *
 * @return its id, or "" when there is no marker
 */
export function activeMarker(markers: MarkerSetting[], picked: string): string {
  return markers.some((marker) => marker.id === picked) ? picked : (markers.at(-1)?.id ?? "");
}

/**
 * The name of the next marker: M and one more than the highest number in use.
 *
 * @param markers the markers
 *
 * @return the id
 */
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

/**
 * Adds a marker; next peak, peak left, peak right and N dB down are relative to a marker (the newest by default), and
 * need one, inheriting its trace number and channel so their `of` and `reference` resolve on the same channel. A
 * `noise` marker takes the x it is placed at; Peak, Min, Noise and the frequency field's marker sit on trace 1.
 *
 * @param markers the markers
 * @param kind the kind
 * @param value the x of an `x` or `noise` marker, or the dB of an `ndb` marker
 * @param of the marker the relative kinds are relative to
 *
 * @return the new list, or the same list when the kind needs a marker and there is none
 */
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

/**
 * Switches the tracking of a peak or next peak marker; switched off, its search runs once more and it stays there.
 *
 * @param markers the markers
 * @param id the marker
 * @param track true to search on every frame
 *
 * @return the new list
 */
export function setTrack(markers: MarkerSetting[], id: string, track: boolean): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, track: track ? undefined : false } : marker));
}

/**
 * Deletes a marker, the markers placed relative to it (and theirs), and the deltas to them.
 *
 * @param markers the markers
 * @param id the marker to delete
 *
 * @return the new list
 */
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

/**
 * Sets or clears the marker a marker is a delta to.
 *
 * @param markers the markers
 * @param id the marker
 * @param reference an earlier marker's id, or "" for none
 *
 * @return the new list
 */
export function setReference(markers: MarkerSetting[], id: string, reference: string): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, reference: reference === "" ? undefined : reference } : marker));
}

/**
 * Sets the trace a marker sits on: the live trace or a memory slot MEM1–MEM4.
 *
 * @param markers the markers
 * @param id the marker
 * @param trace a slot name, or "" for the live trace
 *
 * @return the new list
 */
export function setMarkerTrace(markers: MarkerSetting[], id: string, trace: string): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, trace: trace === "" ? undefined : trace } : marker));
}

/**
 * Sets the layer-2 trace a live marker sits on: its readout is on that trace's result.
 *
 * @param markers the markers
 * @param id the marker
 * @param traceNo the trace number, 1–6
 *
 * @return the new list
 */
export function setMarkerTraceNo(markers: MarkerSetting[], id: string, traceNo: number): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, trace: undefined, trace_no: traceNo } : marker));
}

/**
 * The trace a marker's row select shows: its memory slot, or its layer-2 trace as `T1`–`T6`.
 *
 * @param marker the marker
 *
 * @return the select's value
 */
export function markerPlace(marker: MarkerSetting): string {
  return marker.trace ?? `T${marker.trace_no ?? 1}`;
}

/**
 * The name of the next limit line: L and one more than the highest number in use.
 *
 * @param lines the limit lines
 *
 * @return the id
 */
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

/**
 * A new upper limit line across `from`…`to` (the window's ends), in `unit`.
 *
 * @param lines the stream's lines, for the id
 * @param from the window's first x, in the frame's x unit
 * @param to the window's last x, in the frame's x unit
 * @param unit the line's unit
 * @param level the line's level
 *
 * @return the new line
 */
export function newLimit(lines: LimitSetting[], from: number, to: number, unit: string, level = 0): LimitSetting {
  return { id: nextLimitId(lines), kind: "upper", points: [{ x: from, y: level }, { x: to, y: level }], interp: "lin", unit };
}

/**
 * Where a new limit line lies so that it is seen: the next ten dB above the trace, under the reference level when the
 * device has one. A level in a linear unit starts at the trace's own maximum.
 *
 * @param values the trace
 * @param unit its unit
 * @param reference the reference level, undefined without one
 *
 * @return the level, 0 for a trace without a value
 */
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

/**
 * The summary line of a limit line's section: its kind, trace, unit and point count — `Upper · T1 · dBm · 2
 * points` — with its reference when it is relative.
 *
 * @param line the limit line
 *
 * @return the summary text
 */
export function limitSummary(line: LimitSetting): string {
  const parts = [line.kind === "lower" ? "Lower" : "Upper", `T${line.trace_no ?? 1}`, line.unit, `${line.points.length} points`];
  if (line.relative === true) {
    parts.push(line.reference === "ref_level" ? "rel. ref level" : `rel. ${line.reference ?? ""}`);
  }
  return parts.join(" · ");
}

/**
 * The line's y at each frame x, in the plot's x unit: NaN where the line does not reach. The relative line's
 * reference offsets — shiftX in the frame's x unit, shiftY in its levels — move the line with its reference; the
 * browser draws the geometry, the verdict is the server's.
 *
 * @param line the limit line
 * @param xs the frame's x values, in the plot's x unit
 * @param unit the plot's x unit (`MHz` for a Hz axis scaled to MHz)
 * @param shiftX the reference's x, in the frame's x unit, 0 for none
 * @param shiftY the reference's level, 0 for none
 *
 * @return one y per frame x
 */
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

/** The readout corner's limit line: the smallest worst margin of the evaluated lines. */
export interface LimitCorner {
  passed: boolean;
  worst: number;
  unit: string;
}

/**
 * A header margin or measured ripple as a number: `inf` and `-inf` become the matching infinity, `nan` and anything
 * else NaN; undefined stays undefined.
 *
 * @param value the header's value
 *
 * @return the number, or undefined
 */
function marginNumber(value: number | string | undefined): number | undefined {
  if (value === undefined) {
    return undefined;
  }
  return typeof value === "number" ? value : formatNumber(value);
}

/**
 * The readout corner's limit line of a `limits` report: the smallest worst margin with its unit, or null when the
 * report carries no evaluated line.
 *
 * @param report the frame's limit results
 *
 * @return the corner's line, or null
 */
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

/** The unit of a distance between two values of a unit: dB between two levels. */
function marginUnit(unit: string): string {
  return unit.startsWith("dB") ? "dB" : unit;
}

/** Why each skipped limit line or ripple table gives no verdict. */
function skippedText(entries: { id: string; name: string; passed?: boolean; reason: string }[]): string {
  return entries
    .filter((entry) => entry.passed === undefined)
    .map((entry) => `${entry.name === "" ? entry.id : entry.name} not evaluated: ${entry.reason}`)
    .join("; ");
}

/**
 * The tooltip of the plot's PASS/FAIL badge: the failing lines with their worst margins.
 *
 * @param report the frame's limit results
 *
 * @return the tooltip text
 */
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

/**
 * The tooltip of the plot's ripple PASS/FAIL badge: the failing bands with their measured ripple.
 *
 * @param report the frame's ripple results
 *
 * @return the tooltip text
 */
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

/**
 * A band's measured ripple as the tooltip shows it: two decimals with the unit, the symbol for the header's `inf`,
 * `-inf` and `nan`, and nothing without a point.
 *
 * @param value the band's measured ripple, or undefined
 * @param unit the table's unit
 *
 * @return the text, a leading space when it carries one
 */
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

/** One device trace of a stream: its layer-2 number and its channel. */
export interface DevTrace {
  number: number; // the layer-2 trace number, the channel's index
  channel: string; // the stream's channel id
}

/**
 * The device's own traces of a stream: its `trace[n]` channels. Every one is drawn, so every one has a section, with or
 * without a parameter of its own.
 *
 * @param channels the stream's channel ids
 *
 * @return the device traces, in channel order
 */
export function devTraces(channels: string[]): DevTrace[] {
  return channels.flatMap((channel) => {
    const match = /^trace\[(\d+)\]$/.exec(channel);
    return match === null ? [] : [{ number: Number.parseInt(match[1], 10), channel }];
  });
}

/**
 * The enable switches of the device traces that are off: such a trace delivers no channel, so it has no section.
 *
 * @param schema the device schema
 * @param channels the stream's channel ids
 *
 * @return the `trace[n].enabled` parameters without their channel; none for a stream without trace channels
 */
export function offTraceSwitches(schema: SchemaJson | null, channels: string[]): SchemaParameter[] {
  if (!channels.some((channel) => /^trace\[\d+\]$/.test(channel))) {
    return [];
  }
  return (schema?.parameters ?? []).filter((parameter) => {
    const match = /^(trace\[\d+\])\.enabled$/.exec(parameter.id);
    return match !== null && !channels.includes(match[1]);
  });
}

/**
 * The detector parameter of a channel: the parameter tagged `spectrum.detector` whose id is the channel's own
 * `<id>.detector`, else the stream's `detector` for `trace[1]`; undefined when the schema carries none.
 *
 * @param schema the device schema
 * @param channel the channel's id
 *
 * @return the parameter, or undefined
 */
export function detectorParameter(schema: SchemaJson | null, channel: string): SchemaParameter | undefined {
  const parameters = schema?.parameters ?? [];
  const own = parameters.find((parameter) => parameter.tag === "spectrum.detector" && parameter.id === `${channel}.detector`);
  if (own !== undefined) {
    return own;
  }
  return channel === "trace[1]" ? parameters.find((parameter) => parameter.tag === "spectrum.detector") : undefined;
}

/** A write that gives a channel a detector a noise density can be read with. */
export interface DetectorChange {
  id: string; // the detector parameter
  value: string; // its choice
  label: string;
}

/**
 * What turns a channel's detector into one a noise density can be read with, the RMS detector first.
 *
 * @param schema the device schema
 * @param channel the channel
 * @param values the current device values
 *
 * @return the change, or null when the detector is one already or the device offers none
 */
export function noiseDetector(schema: SchemaJson | null, channel: string, values: Record<string, JsonValue>): DetectorChange | null {
  const parameter = detectorParameter(schema, channel);
  const suited = ["rms", "sample"].flatMap((name) => (parameter?.choices ?? []).filter((choice) => (choice.tag_value || choice.id) === name));
  if (parameter === undefined || parameter.access === "read" || suited.length === 0 || suited.some((choice) => choice.id === values[parameter.id])) {
    return null;
  }
  return { id: parameter.id, value: suited[0].id, label: suited[0].label || suited[0].id };
}

/** The label of a choice parameter's current value, or undefined when the schema carries no such parameter. */
function choiceLabel(parameter: SchemaParameter | undefined, value: JsonValue | undefined): string | undefined {
  if (parameter === undefined || typeof value !== "string") {
    return undefined;
  }
  return parameter.choices?.find((choice) => choice.id === value)?.label ?? value;
}

/**
 * The summary line of a trace section: the readable labels of the trace — the device's mode and detector for a device
 * trace, the layer-2 mode, the average count and the math for a server trace — never a raw id.
 *
 * @param trace the trace's settings
 * @param kind "dev" for a device trace, "srv" for a server trace
 * @param schema the device schema
 * @param values the device values by id
 *
 * @return the summary text
 */
export function traceSummary(trace: TraceSetting, kind: "dev" | "srv", schema: SchemaJson | null, values: Record<string, JsonValue>): string {
  const parts: string[] = [];
  if (kind === "dev") {
    // The device's TRACE menu parameters of this trace: trace[n].mode, trace[n].detector, trace[n].average_count.
    const mode = (schema?.parameters ?? []).find((parameter) => parameter.id === `trace[${trace.id}].mode`);
    const modeLabel = mode === undefined ? undefined : choiceLabel(mode, values[mode.id]);
    if (modeLabel !== undefined) {
      parts.push(modeLabel);
    }
    const source = trace.source === undefined || trace.source === "" ? (schema?.streams?.[0]?.channels?.[0] ?? "") : trace.source;
    const detector = detectorParameter(schema, source);
    const detectorLabel = detector === undefined ? undefined : choiceLabel(detector, values[detector.id]);
    if (detectorLabel !== undefined) {
      parts.push(detectorLabel);
    }
    if (modeLabel === "Average") {
      const count = (schema?.parameters ?? []).find((parameter) => parameter.id === `trace[${trace.id}].average_count`);
      const value = count === undefined ? undefined : values[count.id];
      if (typeof value === "number") {
        parts.push(`avg ${value}`);
      }
    }
    return parts.join(" · ");
  }
  parts.push(trace_modes.find((mode) => mode.id === trace.mode)?.label ?? trace.mode);
  if (trace.mode === "average") {
    parts.push(`avg ${trace.count ?? 10}`);
  }
  const math = trace.math ?? "";
  if (math !== "") {
    parts.push(mathLabel(math));
  }
  return parts.join(" · ");
}

/**
 * The readable label of a trace's math: `Ta − Tb`, `Ta + Tb` or `Ta − MEMn`.
 *
 * @param math the trace's math field
 *
 * @return the label
 */
export function mathLabel(math: string): string {
  if (math.startsWith("MEM")) {
    return `Ta − ${math}`;
  }
  if (math.startsWith("+")) {
    return `Ta + ${math.slice(1)}`;
  }
  return `Ta − ${math}`;
}

/** The marker kinds a marker section's kind select offers. */
export const marker_kinds: MarkerKind[] = ["peak", "min", "next_peak", "peak_left", "peak_right", "x", "noise", "ndb"];

/** The readable label of a marker kind. */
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

/**
 * The summary line of a marker section: its kind, trace and delta reference — `Next peak · T1 · Δ M1` — with "off"
 * when the marker is switched off.
 *
 * @param marker the marker
 *
 * @return the summary text
 */
export function markerSummary(marker: MarkerSetting): string {
  const place = markerPlace(marker);
  const parts = [markerKindLabel(marker.kind), ...(place === "T1" ? [] : [place])];
  if (marker.reference !== undefined && marker.reference !== "") {
    parts.push(`Δ ${marker.reference}`);
  }
  if (marker.enabled === false) {
    parts.push("off");
  }
  return parts.join(" · ");
}

/**
 * The summary line of a memory section: its slot, the stored time and the trace it was stored from — `MEM1 · 12:07:10 ·
 * from T1` — or "empty".
 *
 * @param slot the slot's name
 * @param file the slot's stored frame, or undefined when it holds none
 *
 * @return the summary text
 */
export function memorySummary(slot: string, file: DecodedFrame | undefined): string {
  if (file === undefined) {
    return `${slot} · empty`;
  }
  const clock = clockOf(file);
  const trace = (file.header as { measure?: { trace?: number } }).measure?.trace ?? 1;
  const parts = [slot];
  if (clock !== "") {
    parts.push(clock);
  }
  parts.push(`from T${trace}`);
  return parts.join(" · ");
}

/** One marker of the `measure.set` answer. */
export interface AnswerMarker {
  id: string;
  kind: MarkerKind;
  channel?: string;
  trace?: string;
  trace_no?: number;
  x?: number;
  of?: string;
  db?: number;
  reference?: string;
  track?: boolean;
  enabled?: boolean;
}

/**
 * The marker list of the `measure.set` answer as the settings' markers: the server's effective list after the chain
 * rule, which the client adopts.
 *
 * @param answer the answer's markers, or undefined
 *
 * @return the marker settings
 */
export function adoptMarkers(answer: AnswerMarker[] | undefined): MarkerSetting[] {
  return (answer ?? []).map((marker) => {
    const out: MarkerSetting = { id: marker.id, kind: marker.kind };
    if (marker.channel !== undefined) {
      out.channel = marker.channel;
    }
    if (marker.trace !== undefined) {
      out.trace = marker.trace;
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

/**
 * Places the active marker at an x (a click, a drag, a keyboard move): an already-fixed marker (`x` or `noise`) keeps
 * its kind and moves its x, a tracking marker becomes a fixed `x` marker there — a placed marker stops tracking — and a
 * new `x` marker is added when the stream has none. A placed marker keeps its channel and trace number; a new one takes
 * the channel and trace number passed, the stream's default trace when none is (a trace view's click keeps the
 * marker's, a split plot's new marker sits on the plot's trace, a VNA tile's on its channel).
 *
 * @param markers the markers
 * @param activeId the active marker's id, or "" for none
 * @param x the x to place at, in the frame's x unit
 * @param channel the channel to place on, or undefined to keep the marker's
 * @param traceNo the layer-2 trace a new marker sits on, or undefined for the stream's default (trace 1)
 *
 * @return the new list
 */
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
    return { id: marker.id, kind: "x", ...placed, x, reference: marker.reference, trace_no: marker.trace_no, ...(marker.trace === undefined ? {} : { trace: marker.trace }) };
  });
}

/**
 * The `measure` header of a frame, when layer 2 processed it for this client.
 *
 * @param frame the frame
 *
 * @return the header field, or null
 */
export function measureOfFrame(frame: DecodedFrame | null): MeasureHeader | null {
  const measure = (frame?.header as { measure?: MeasureHeader } | undefined)?.measure ?? null;
  if (measure === null || measure.measurement === null || measure.measurement === undefined) {
    return measure;
  }
  return { ...measure, measurement: withoutNullLevels(measure.measurement) };
}

/**
 * The measurement readout with the server's null levels read as absent: nlohmann writes null where a level would be
 * −inf, and a null would reach the formatters as a number.
 *
 * @param readout the readout
 *
 * @return the readout without its null fields
 */
function withoutNullLevels(readout: MeasurementReadout): MeasurementReadout {
  const out: Record<string, unknown> = { ...readout };
  for (const key of Object.keys(out)) {
    if (out[key] === null) {
      delete out[key];
    }
  }
  return out as unknown as MeasurementReadout;
}

/**
 * Whether two x axes are the same: the unit and the points form (a grid's start, stop and count, or the points vector) —
 * the same check the trace math's axis rule makes.
 *
 * @param a the shown frame's x axis
 * @param b the memory's x axis
 *
 * @return whether the memory can be drawn on or divided into the frame
 */
export function sameAxis(a: Axis | undefined, b: Axis | undefined): boolean {
  if (a === undefined || b === undefined) {
    return a === b;
  }
  // The unit and the points form: a grid axis never equals a points axis, as on the server (measure/processor.cpp).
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

/**
 * The bytes of a memory file's base64.
 *
 * @param base64 the file's bytes as base64
 *
 * @return the bytes
 */
export function decodeBytes(base64: string): Uint8Array {
  const text = atob(base64);
  const bytes = new Uint8Array(text.length);
  for (let index = 0; index < text.length; ++index) {
    bytes[index] = text.charCodeAt(index);
  }
  return bytes;
}

/**
 * A memory file as the answer of a store or a load carries it: the base64 of the binary frame message.
 *
 * @param base64 the file's bytes
 *
 * @return the frame inside
 */
export function decodeFile(base64: string): DecodedFrame {
  return decodeFrame(decodeBytes(base64).buffer as ArrayBuffer);
}

/**
 * A file read for `measure.load`: the base64 of its bytes.
 *
 * @param file the file
 *
 * @return the bytes as base64
 */
export async function encodeFile(file: File): Promise<string> {
  const bytes = new Uint8Array(await file.arrayBuffer());
  let text = "";
  for (const byte of bytes) {
    text += String.fromCharCode(byte);
  }
  return btoa(text);
}

/**
 * The writable parameter of a tag, or undefined when the schema has none or it is read-only. Marker → Center and
 * Reference level, and the keyboard's `c`, write the active marker's readout to it.
 *
 * @param schema the device schema
 * @param tag the semantic tag
 *
 * @return the parameter, or undefined
 */
export function writableParameter(schema: SchemaJson | null, tag: string): SchemaParameter | undefined {
  return (schema?.parameters ?? []).find((parameter) => parameter.tag === tag && parameter.access !== "read");
}

/**
 * The centre of the current window in the frame's x unit: the parameter tagged `spectrum.center`, else the midpoint of
 * `spectrum.start` and `spectrum.stop`, else 0. The Noise marker is placed here.
 *
 * @param schema the device schema
 * @param values the device values by id
 *
 * @return the centre, in Hz for a frequency window
 */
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

/**
 * The layer-2 state as the provenance line shows it: one numbered segment per trace that processes — `T1 average 7/10`,
 * `T2 max hold 12 of 14 sweeps`, `T3 view` — and a separate trailing `on device average` segment. A view segment
 * carries no count: its frozen count stays in the header entry.
 *
 * @param measure the header field
 *
 * @return the segments, empty when no trace processes
 */
export function measureSegments(measure: MeasureHeader | null): string[] {
  if (measure === null) {
    return [];
  }
  const segments: string[] = [];
  for (const entry of measure.traces) {
    const missed = entry.sweeps > entry.count;
    switch (entry.mode) {
      case "average": {
        let text = `T${entry.id} average ${Math.min(entry.count, entry.average_count)}/${entry.average_count}`;
        if (missed) {
          text += `, ${entry.sweeps - entry.count} sweeps missed`;
        }
        segments.push(text);
        break;
      }
      case "max_hold":
      case "min_hold": {
        const name = entry.mode === "max_hold" ? "max hold" : "min hold";
        segments.push(
          missed ? `T${entry.id} ${name} ${entry.count} of ${entry.sweeps} sweeps` : `T${entry.id} ${name} ${entry.count} ${entry.count === 1 ? "sweep" : "sweeps"}`,
        );
        break;
      }
      case "view":
        segments.push(`T${entry.id} view`);
        break;
      case "clear_write":
      case "blank":
        break; // a clear_write trace does not process and a blank one carries no entry
    }
  }
  if (measure.device_trace_mode !== undefined) {
    segments.push(`on device ${measure.device_trace_mode.replace("_", " ")}`);
  }
  const chain = measure.transducers;
  if (chain !== null && chain !== undefined) {
    segments.push(`transducers ${chain.factors.map((factor) => factor.name).join(", ")}`, ...chain.warnings);
  }
  segments.push(...(measure.deembed?.warnings ?? []));
  return segments;
}

/**
 * The calibration and correction state of a frame: the value of the parameter tagged `vna.calibration` in its
 * provenance, `uncalibrated` when the frame says so, and each transducer that is on.
 *
 * @param frame the frame
 * @param schema the device schema
 *
 * @return the texts, empty when the device has none
 */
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

/** One memory the provenance line names: the slot and its stored frame. */
export interface MemoryNote {
  slot: string;
  frame: DecodedFrame;
}

/**
 * A frame's time as `12:03:44`, or "" when its header carries no valid time.
 *
 * @param frame the frame
 *
 * @return the clock text
 */
function clockOf(frame: DecodedFrame): string {
  const time = new Date(frame.header.time);
  return Number.isNaN(time.getTime()) ? "" : time.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
}

/** The bin noise bandwidth of a spectrum the server computed from IQ, "" for a device's trace. */
function rbwOfFft(frame: DecodedFrame): string {
  const rbw = frame.header.provenance["fft.rbw"];
  if (typeof rbw !== "number") {
    return "";
  }
  const parts = formatSI(rbw, "Hz");
  return `RBW ${parts.mantissa} ${parts.unit}`;
}

/**
 * The compact provenance line under every trace: device, time, sweep, layer-2 state, each shown memory with its time,
 * calibration.
 *
 * @param frame the shown frame
 * @param schema the device schema
 * @param memories the shown memories, in slot order
 *
 * @return the line
 */
export function provenanceLine(frame: DecodedFrame, schema: SchemaJson, memories: MemoryNote[] = []): string {
  const sweep = frame.header.device_sweep_count ?? frame.header.sequence;
  const shown = memories.map((memory) => {
    const clock = clockOf(memory.frame);
    return clock === "" ? memory.slot : `${memory.slot} · ${clock}`;
  });
  return [clockOf(frame), `sweep ${sweep}`, rbwOfFft(frame), ...measureSegments(measureOfFrame(frame)), ...shown, ...calibrationText(frame, schema)]
    .filter((part) => part !== "")
    .join(" · ");
}

/** The factors of the x axis prefixes the plot scales a Hz axis to (lib/plot.ts). */
const x_factors: Record<string, number> = { kHz: 1e3, MHz: 1e6, GHz: 1e9 };

/**
 * An x value in the plot's scaled unit.
 *
 * @param x the value in the frame's x unit
 * @param plotUnit the plot's x unit (`MHz` for a Hz axis scaled to MHz)
 *
 * @return the value on the plot's axis
 */
export function plotX(x: number, plotUnit: string): number {
  return x / (x_factors[plotUnit] ?? 1);
}

/**
 * A plot x value back in the frame's x unit, the inverse of {@link plotX}: a click's position becomes a marker's x.
 *
 * @param x the value on the plot's axis
 * @param plotUnit the plot's x unit
 *
 * @return the value in the frame's x unit
 */
export function frameX(x: number, plotUnit: string): number {
  return x * (x_factors[plotUnit] ?? 1);
}

/**
 * The level a marker is drawn at: its value, or for a complex value its magnitude in dB as the plot draws it.
 *
 * @param y the readout's y
 *
 * @return the level, or null when there is none
 */
export function plotLevel(y: Readout["y"]): number | null {
  if (y === undefined) {
    return null;
  }
  if (typeof y === "number") {
    return y;
  }
  return 10 * Math.log10(y.re * y.re + y.im * y.im);
}

/** One line of the plot's readout corner: the marker's name, its x and y, its Δ and its note. */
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

/**
 * A header number as a number: `inf` and `-inf` become the matching infinity, `nan` and anything else NaN.
 *
 * @param value the header's value
 *
 * @return the number
 */
function formatNumber(value: number | string | undefined): number {
  if (typeof value === "number") {
    return value;
  }
  return value === "inf" ? Infinity : value === "-inf" ? -Infinity : NaN;
}

/**
 * A number as the corner shows it: with `digits` decimals, ∞ and −∞ for the infinities, an em dash for NaN.
 *
 * @param value the number
 * @param digits the decimals of a finite value
 *
 * @return its text
 */
export function cornerNumber(value: number, digits = 2): string {
  if (Number.isFinite(value)) {
    return numberText(value.toFixed(digits));
  }
  return value === Infinity ? "∞" : value === -Infinity ? "−∞" : "—";
}

/**
 * The corner's y of a complex readout in the tile's format: the server's `formats` of the point — the browser computes
 * no format; an em dash when the frame carries none.
 *
 * @param formats the readout's formats, or null or undefined
 * @param format the tile's format — logmag, returnloss, phase, magphase, vswr, delay, polar, smith (R + jX) or smith_z_mag, smith_y, smith_y_mag; undefined: the dB magnitude
 *
 * @return the mantissa text and the unit text
 */
function complexCorner(formats: PointFormats | null | undefined, format: string | undefined): { y: string; yu: string } {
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

/**
 * The lines of the readout corner of a plot: every marker of the list, one line each, the active one marked, a delta
 * marker with its Δ values and a marker the frame did not find with its warnings. A complex readout shows the tile's
 * format of the server's point formats.
 *
 * @param readouts the frame's marker readouts to list
 * @param xUnit the frame's x unit, `Hz` or `s`
 * @param activeId the active marker's id
 * @param step the distance of two points of the frame, which sets the decimals of every x
 * @param format the tile's format of the complex readouts' y, undefined for the dB magnitude
 *
 * @return one row per readout, in the readouts' order
 */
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
      const complex = complexCorner(readout.formats, format);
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

/**
 * The frame channel index a live marker's readout sits on: its `channel` by id, else the delivered channel of its trace
 * — the header entry's position — else the first channel with its trace's source id, which is what a `trace_no` naming
 * a blank trace reads.
 *
 * @param readout the readout
 * @param setting the marker's setting, when the frame's readouts have one
 * @param channelIds the frame's channel ids, in order
 * @param header the frame's `measure` header
 * @param traces the settings' traces
 * @param firstChannel the stream's first channel's id
 *
 * @return the index, or null when the marker sits on a memory or no channel resolves
 */
export function readoutChannelIndex(
  readout: Readout,
  setting: MarkerSetting | undefined,
  channelIds: string[],
  header: MeasureHeader | null,
  traces: TraceSetting[],
  firstChannel: string,
): number | null {
  if (!readout.found || (setting?.trace !== undefined && setting.trace !== "")) {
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
  const spec = traces[traceNo - 1];
  const source = spec?.source === undefined || spec.source === "" ? firstChannel : spec.source;
  return channelIds.includes(source) ? channelIds.indexOf(source) : null;
}
