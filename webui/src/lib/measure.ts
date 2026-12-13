/**
 * Layer 2 in the web UI (doc/webui.md#layer-2): the settings a client sends with `measure.set`, the marker list edits, and
 * the texts of the `measure` header of a processed frame (doc/protocol.md#layer-2). Pure functions, no Svelte.
 */

import { formatQuantity, formatValue } from "./format";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";
import type { DecodedFrame } from "./protocol";

export type TraceMode = "clear_write" | "average" | "max_hold" | "min_hold";
export type MarkerKind = "x" | "peak" | "min" | "next_peak" | "peak_left" | "peak_right" | "ndb" | "noise";

/** One marker as `measure.set` takes it. */
export interface MarkerSetting {
  id: string;
  kind: MarkerKind;
  channel?: string; // the channel the marker reads; the stream's first when unset
  x?: number;
  of?: string;
  db?: number;
  reference?: string;
  track?: boolean;
}

/** The settings of one stream. */
export interface StreamSettings {
  trace_mode: TraceMode;
  average_count: number;
  excursion: number;
  markers: MarkerSetting[];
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
}

/** The `measure` field of a processed frame's header. */
export interface MeasureHeader {
  trace_mode: TraceMode;
  average_count: number;
  count: number;
  sweeps: number;
  device_trace_mode?: string;
  markers: Readout[];
}

export const trace_modes: { id: TraceMode; label: string }[] = [
  { id: "clear_write", label: "Clear/write" },
  { id: "average", label: "Average" },
  { id: "max_hold", label: "Max hold" },
  { id: "min_hold", label: "Min hold" },
];

/**
 * The settings of a stream nobody changed yet.
 *
 * @return clear/write, average count 10, excursion 6 dB, no markers
 */
export function defaultSettings(): StreamSettings {
  return { trace_mode: "clear_write", average_count: 10, excursion: 6, markers: [] };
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
 * need one. A `noise` marker takes the x it is placed at.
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
  const known = markers.some((marker) => marker.id === of);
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
      return known ? [...markers, { id, kind, of }] : markers;
    case "ndb":
      return known ? [...markers, { id, kind, of, db: value ?? 3 }] : markers;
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
 * Places the active marker at an x (a click, a drag, a keyboard move): an already-fixed marker (`x` or `noise`) keeps
 * its kind and moves its x, a tracking marker becomes a fixed `x` marker there — a placed marker stops tracking — and a
 * new `x` marker is added when the stream has none (doc/webui.md#layer-2). A VNA tile passes its shown channel, so the
 * placed marker reads that channel; the trace views pass none and the marker keeps its channel.
 *
 * @param markers the markers
 * @param activeId the active marker's id, or "" for none
 * @param x the x to place at, in the frame's x unit
 * @param channel the channel to place on, or undefined to keep the marker's
 *
 * @return the new list
 */
export function placeMarker(markers: MarkerSetting[], activeId: string, x: number, channel?: string): MarkerSetting[] {
  const placed = channel === undefined ? {} : { channel };
  if (activeId === "") {
    return [...markers, { id: nextMarkerId(markers), kind: "x", ...placed, x }];
  }
  return markers.map((marker) => {
    if (marker.id !== activeId) {
      return marker;
    }
    if (marker.kind === "x" || marker.kind === "noise") {
      return { ...marker, ...placed, x };
    }
    return { id: marker.id, kind: "x", ...placed, x, reference: marker.reference };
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
 * The layer-2 state as the provenance line shows it: `average 7/10`, `max hold 12 of 14 sweeps`, `on device average`.
 *
 * @param measure the header field
 *
 * @return the text, empty under clear/write
 */
export function measureLabel(measure: MeasureHeader | null): string {
  if (measure === null || measure.trace_mode === "clear_write") {
    return "";
  }
  const missed = measure.sweeps > measure.count;
  let text: string;
  if (measure.trace_mode === "average") {
    text = `average ${Math.min(measure.count, measure.average_count)}/${measure.average_count}`;
    if (missed) {
      text += `, ${measure.sweeps - measure.count} sweeps missed`;
    }
  } else {
    const name = measure.trace_mode === "max_hold" ? "max hold" : "min hold";
    text = missed ? `${name} ${measure.count} of ${measure.sweeps} sweeps` : `${name} ${measure.count} ${measure.count === 1 ? "sweep" : "sweeps"}`;
  }
  if (measure.device_trace_mode !== undefined) {
    text += ` on device ${measure.device_trace_mode.replace("_", " ")}`;
  }
  return text;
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

/**
 * The compact provenance line under every trace (doc/webui.md#layer-2): device, time, sweep, layer-2 state, calibration.
 *
 * @param frame the shown frame
 * @param schema the device schema
 * @param deviceName the device's display name
 *
 * @return the line
 */
export function provenanceLine(frame: DecodedFrame, schema: SchemaJson, deviceName: string): string {
  const time = new Date(frame.header.time);
  const clock = Number.isNaN(time.getTime()) ? "" : time.toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit", hour12: false });
  const sweep = frame.header.device_sweep_count ?? frame.header.sequence;
  return [deviceName, clock, `sweep ${sweep}`, measureLabel(measureOfFrame(frame)), ...calibrationText(frame, schema)].filter((part) => part !== "").join(" · ");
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

/** One row of the marker table. */
export interface MarkerRow {
  id: string;
  x: string;
  y: string;
  delta: string;
  extra: string;
  warnings: string;
}

/**
 * A level for the table: in its unit, or a complex value as magnitude in dB and phase in degrees.
 *
 * @param y the readout's y
 * @param unit the channel unit
 *
 * @return the text
 */
function levelText(y: Readout["y"], unit: string): string {
  if (y === undefined) {
    return "";
  }
  if (typeof y === "number") {
    return formatQuantity(y, unit, 6);
  }
  const magnitude = 10 * Math.log10(y.re * y.re + y.im * y.im);
  const phase = (Math.atan2(y.im, y.re) * 180) / Math.PI;
  return `${magnitude.toFixed(2)} dB ∠ ${phase.toFixed(1)}°`;
}

/**
 * The marker table of a frame's readouts.
 *
 * @param readouts the readouts
 * @param xUnit the frame's x unit
 *
 * @return one row per marker
 */
export function markerRows(readouts: Readout[], xUnit: string): MarkerRow[] {
  return readouts.map((readout) => {
    if (!readout.found) {
      return { id: readout.id, x: "not found", y: "", delta: "", extra: "", warnings: readout.warnings.join("; ") };
    }
    const delta =
      readout.dx !== undefined && readout.dy !== undefined ? `Δ ${formatQuantity(readout.dx, xUnit, 6)}, ${readout.dy >= 0 ? "+" : ""}${readout.dy.toFixed(2)} dB` : "";
    const extra =
      readout.left !== undefined && readout.right !== undefined && readout.bandwidth !== undefined
        ? `${formatQuantity(readout.left, xUnit, 6)} – ${formatQuantity(readout.right, xUnit, 6)}, BW ${formatQuantity(readout.bandwidth, xUnit, 6)}`
        : readout.noise !== undefined
          ? formatQuantity(readout.noise, `${readout.unit}/Hz`, 6)
          : "";
    return {
      id: readout.id,
      x: formatQuantity(readout.x ?? 0, xUnit, 6),
      y: levelText(readout.y, readout.unit),
      delta,
      extra,
      warnings: readout.warnings.join("; "),
    };
  });
}
