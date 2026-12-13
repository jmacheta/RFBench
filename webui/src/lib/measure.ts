/**
 * Layer 2 in the web UI (doc/webui.md#layer-2): the settings a client sends with `measure.set`, the marker list edits, and
 * the texts of the `measure` header of a processed frame (doc/protocol.md#layer-2). Pure functions, no Svelte.
 */

import { formatQuantity, formatValue } from "./format";
import type { SchemaJson } from "./panel";
import type { DecodedFrame } from "./protocol";

export type TraceMode = "clear_write" | "average" | "max_hold" | "min_hold";
export type MarkerKind = "x" | "peak" | "next_peak" | "ndb";

/** One marker as `measure.set` takes it. */
export interface MarkerSetting {
  id: string;
  kind: MarkerKind;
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
 * Adds a marker; next peak and N dB down are relative to a marker (the newest by default), and need one.
 *
 * @param markers the markers
 * @param kind the kind
 * @param value the x of an `x` marker, or the dB of an `ndb` marker
 * @param of the marker next peak and N dB down are relative to
 *
 * @return the new list, or the same list when the kind needs a marker and there is none
 */
export function addMarker(markers: MarkerSetting[], kind: MarkerKind, value?: number, of = markers.at(-1)?.id): MarkerSetting[] {
  const id = nextMarkerId(markers);
  const known = markers.some((marker) => marker.id === of);
  switch (kind) {
    case "peak":
      return [...markers, { id, kind }];
    case "x":
      return [...markers, { id, kind, x: value ?? 0 }];
    case "next_peak":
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
