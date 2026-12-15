/**
 * Layer 2 in the web UI (doc/webui.md#layer-2): the settings a client sends with `measure.set`, the marker list edits, and
 * the texts of the `measure` header of a processed frame (doc/protocol.md#layer-2). Pure functions, no Svelte.
 */

import { commaNumber, formatParts, formatQuantity, formatSI, formatValue } from "./format";
import { siUnit, type JsonValue, type SchemaJson, type SchemaParameter } from "./panel";
import { decodeFrame, type Axis, type DecodedFrame } from "./protocol";

export type TraceMode = "clear_write" | "average" | "max_hold" | "min_hold" | "view" | "blank";
export type MarkerKind = "x" | "peak" | "min" | "next_peak" | "peak_left" | "peak_right" | "ndb" | "noise";

/** One layer-2 trace as `measure.set` takes it (doc/protocol.md#layer-2); its number is its id. */
export interface TraceSetting {
  id: number; // 1–6
  source?: string; // the channel it processes; the stream's first when unset
  mode: TraceMode;
  count?: number; // the average count, 2–10000, used by `average`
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
}

/** The settings of one stream. */
export interface StreamSettings {
  traces: TraceSetting[]; // the layer-2 traces 1–6
  excursion: number;
  markers: MarkerSetting[];
  memory_math?: string; // the memory slot the live trace is divided by; none when unset
}

/** One marker readout of the `measure` header. */
export interface Readout {
  id: string;
  channel: string;
  found: boolean;
  unit: string;
  x?: number;
  y?: number | { re: number; im: number };
  dx?: number;
  dy?: number;
  left?: number;
  right?: number;
  bandwidth?: number;
  noise?: number;
  warnings: string[];
  trace?: string; // the memory slot the marker is on; the live trace when unset
}

/** One non-blank trace's entry in the `measure` header (doc/protocol.md#layer-2). */
export interface TraceEntry {
  id: number;
  source: string; // the trace's resolved channel id
  mode: TraceMode;
  average_count: number;
  count: number;
  sweeps: number;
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
}

/** The memory slots, in their order (doc/measurement.md#memory-traces). */
export const memory_slots = ["MEM1", "MEM2", "MEM3", "MEM4"] as const;

/** The six layer-2 traces, in their order (doc/measurement.md#traces). */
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
 * The settings of a stream nobody changed yet: trace 1 clear/write on the stream's first channel, traces 2–6 blank.
 *
 * @return the defaults
 */
export function defaultSettings(): StreamSettings {
  const traces: TraceSetting[] = trace_ids.map((id) => ({ id, source: "", mode: id === 1 ? "clear_write" : "blank", count: 10 }));
  return { traces, excursion: 6, markers: [] };
}

/**
 * The trace numbers the tile draws: the non-blank ones minus the hidden (doc/webui.md#layer-2).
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
 * Sets the trace a marker sits on: the live trace or a memory slot MEM1–MEM4 (doc/webui.md#layer-2).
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
 * Sets the layer-2 trace a live marker sits on: its readout is on that trace's result (doc/measurement.md#markers).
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
 * Places the active marker at an x (a click, a drag, a keyboard move): an already-fixed marker (`x` or `noise`) keeps
 * its kind and moves its x, a tracking marker becomes a fixed `x` marker there — a placed marker stops tracking — and a
 * new `x` marker is added when the stream has none (doc/webui.md#layer-2). A placed marker keeps its channel and trace
 * number; a new one takes the channel and trace number passed, the stream's default trace when none is (a trace view's
 * click keeps the marker's, a split plot's new marker sits on the plot's trace, a VNA tile's on its channel).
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
    return { id: marker.id, kind: "x", ...placed, x, reference: marker.reference, trace_no: marker.trace_no };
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
  return (frame?.header as { measure?: MeasureHeader } | undefined)?.measure ?? null;
}

/**
 * Whether two x axes are the same: the unit and the points form (a grid's start, stop and count, or the points vector) —
 * the same check the trace math's axis rule makes (doc/measurement.md#trace-math).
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
 * Whether a device write of a parameter may happen: the schema carries a writable one and this client has control
 * (doc/webui.md#layer-2). The value itself comes from the active marker's readout, which the caller reads.
 *
 * @param parameter the writable parameter, or undefined
 * @param hasControl whether this client controls the device
 *
 * @return whether the write may happen; narrows the parameter to a defined one
 */
export function mayWrite(parameter: SchemaParameter | undefined, hasControl: boolean): parameter is SchemaParameter {
  return parameter !== undefined && hasControl;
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

/** One memory the provenance line names: the slot and its stored frame (doc/webui.md#layer-2). */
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

/**
 * The compact provenance line under every trace (doc/webui.md#layer-2): device, time, sweep, layer-2 state, each shown
 * memory with its time, calibration.
 *
 * @param frame the shown frame
 * @param schema the device schema
 * @param deviceName the device's display name
 * @param memories the shown memories, in slot order
 *
 * @return the line
 */
export function provenanceLine(frame: DecodedFrame, schema: SchemaJson, deviceName: string, memories: MemoryNote[] = []): string {
  const sweep = frame.header.device_sweep_count ?? frame.header.sequence;
  const shown = memories.map((memory) => {
    const clock = clockOf(memory.frame);
    return clock === "" ? memory.slot : `${memory.slot} · ${clock}`;
  });
  return [deviceName, clockOf(frame), `sweep ${sweep}`, ...measureSegments(measureOfFrame(frame)), ...shown, ...calibrationText(frame, schema)]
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
  y: string; // the level, one decimal
  yu: string; // the channel unit, or `dB ∠ phase°` for a complex value
  delta: string; // `Δ 1,6 MHz / −3,5 dB` for a delta marker, "" for none
  extra: string; // the crossings and BW of an N dB down marker or the density of a noise marker, "" for none
  warn: string; // the warnings of a found marker joined with "; ", "" for none
  note: string; // `not found — the warnings`, "" for a found marker
}

/**
 * The lines of the readout corner of a plot: every marker of the list, one line each, the active one marked, a delta
 * marker with its Δ values and a marker the frame did not find with its warnings (doc/webui.md#layer-2). The numbers
 * carry the decimal comma of the UI's readouts.
 *
 * @param readouts the frame's marker readouts to list
 * @param xUnit the frame's x unit, `Hz` or `s`
 * @param activeId the active marker's id
 *
 * @return one row per readout, in the readouts' order
 */
export function cornerRows(readouts: Readout[], xUnit: string, activeId: string): CornerRow[] {
  return readouts.map((readout) => {
    const base = { id: readout.id, active: readout.id === activeId, found: readout.found };
    if (!readout.found) {
      const warnings = readout.warnings.join("; ");
      return { ...base, x: "", xu: "", y: "", yu: "", delta: "", extra: "", warn: "", note: warnings === "" ? "not found" : `not found — ${warnings}` };
    }
    const x = siUnit(xUnit) ? formatSI(readout.x ?? 0, xUnit) : formatParts(readout.x ?? 0, xUnit);
    let y = "";
    let yu = readout.unit;
    if (typeof readout.y === "number") {
      y = commaNumber(readout.y.toFixed(1));
    } else if (readout.y !== undefined) {
      const magnitude = 10 * Math.log10(readout.y.re * readout.y.re + readout.y.im * readout.y.im);
      const phase = (Math.atan2(readout.y.im, readout.y.re) * 180) / Math.PI;
      y = commaNumber(magnitude.toFixed(1));
      yu = `dB ∠ ${commaNumber(phase.toFixed(1))}°`;
    }
    const delta =
      readout.dx !== undefined && readout.dy !== undefined
        ? `Δ ${partsText(siUnit(xUnit) ? formatSI(readout.dx, xUnit) : formatParts(readout.dx, xUnit))} / ${commaNumber(readout.dy.toFixed(1))} dB`
        : "";
    const si = (value: number): string => {
      const parts = siUnit(xUnit) ? formatSI(value, xUnit) : formatParts(value, xUnit);
      return partsText(parts);
    };
    const extra =
      readout.left !== undefined && readout.right !== undefined && readout.bandwidth !== undefined
        ? `${si(readout.left)} – ${si(readout.right)}, BW ${si(readout.bandwidth)}`
        : readout.noise !== undefined
          ? commaNumber(formatQuantity(readout.noise, `${readout.unit}/Hz`, 6))
          : "";
    return { ...base, x: x.mantissa, xu: x.unit, y, yu, delta, extra, warn: readout.warnings.join("; "), note: "" };
  });
}

/**
 * A mantissa and its unit as one text: `1,6 MHz`, or the mantissa alone for an empty unit.
 *
 * @param parts the value's parts
 *
 * @return the text
 */
function partsText(parts: { mantissa: string; unit: string }): string {
  return parts.unit === "" ? parts.mantissa : `${parts.mantissa} ${parts.unit}`;
}

/**
 * The frame channel index a live marker's readout sits on (doc/webui.md#layer-2): its `channel` by id, else the
 * delivered channel of its trace — the header entry's position — else the first channel with its trace's source id,
 * which is what a `trace_no` naming a blank trace reads.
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
