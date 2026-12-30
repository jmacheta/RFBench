/** Every channel has a trace of its own, whose number stays when other channels come and go; further ones derive from them. */

import { clockText } from "./format";

import { detectorParameter } from "./markers";
import { measureOfFrame, sameAxis, trace_modes, type MarkerSetting, type MeasureHeader, type TraceMode, type TraceSetting } from "./measure";
import type { JsonValue, SchemaJson, SchemaParameter } from "./panel";
import type { DecodedFrame } from "./protocol";

export const trace_limit = 12;

const s_parameters = ["s11", "s21", "s12", "s22"];

/** It goes by its name instead of a number. */
export const isS = (source: string): boolean => s_parameters.includes(source);

export function baseNumber(channel: string, channels: string[]): number {
  const numbered = /^trace\[(\d+)\]$/.exec(channel);
  if (numbered !== null) {
    return Number.parseInt(numbered[1], 10);
  }
  return (isS(channel) ? s_parameters : channels).indexOf(channel) + 1;
}

/** The others are derived ones the user added. */
export function isBase(trace: Pick<TraceSetting, "id" | "source">, channels: string[]): boolean {
  return baseNumber(trace.source, channels) === trace.id;
}

/** One of every channel, with the user's changes, and the derived ones whose channel is there. */
export function effectiveTraces(kept: TraceSetting[], channels: string[]): TraceSetting[] {
  const base = channels
    .map((source): TraceSetting => {
      const id = baseNumber(source, channels);
      return { mode: "clear_write", count: 10, ...kept.find((trace) => trace.id === id && trace.source === source), id, source };
    })
    .filter((trace) => trace.id <= trace_limit);
  const derived = kept.filter((trace) => channels.includes(trace.source) && !base.some((own) => own.id === trace.id));
  return [...base, ...derived].sort((a, b) => a.id - b.id);
}

/** The channels that are off keep theirs; null when all are taken. */
export function freeNumber(traces: TraceSetting[], channels: string[], off: number[]): number | null {
  const taken = new Set([...traces.map((trace) => trace.id), ...off, ...(channels.some(isS) ? s_parameters.map((_, at) => at + 1) : [])]);
  for (let id = 1; id <= trace_limit; ++id) {
    if (!taken.has(id)) {
      return id;
    }
  }
  return null;
}

function modeWord(mode: TraceMode, count: number): string {
  return mode === "average" ? `avg ${count}` : mode === "max_hold" ? "max" : mode === "min_hold" ? "min" : mode === "view" ? "view" : "";
}

type Named = Pick<TraceSetting, "id" | "source"> & Partial<Pick<TraceSetting, "mode" | "count" | "math">>;

/** `T1`, `S11`, `S11 avg 16` */
export function traceName(trace: Named, channels: string[]): string {
  if (!isS(trace.source)) {
    return `T${trace.id}`;
  }
  const own = trace.source.toUpperCase();
  if (isBase(trace, channels)) {
    return own;
  }
  return `${own} ${modeWord(trace.mode ?? "clear_write", trace.count ?? 10) || `T${trace.id}`}`;
}

/** `T5` when there is none */
export function nameOf(id: number, traces: TraceSetting[], channels: string[]): string {
  const trace = traces.find((candidate) => candidate.id === id);
  return trace === undefined ? `T${id}` : traceName(trace, channels);
}

export interface LiveTrace {
  id: number;
  source: string;
  index: number;
}

/** The processed ones the header names, then the channels it passed on as they are. */
export function liveTraces(ids: string[], header: MeasureHeader | null, channels: string[]): LiveTrace[] {
  const entries = header?.traces ?? [];
  return ids
    .map((id, index) => (index < entries.length ? { id: entries[index].id, source: id, index } : { id: baseNumber(id, channels.includes(id) ? channels : ids), source: id, index }))
    .sort((a, b) => a.id - b.id);
}

export const memory_limit = 4;

export interface StoredMemory {
  trace: number;
  slot: number; // 1–4
  name: string; // "": after its trace
  frame: DecodedFrame;
  shown: boolean;
}

/** `Through`, `S21 mem 1` */
export function memoryName(trace: number, slot: number, traces: TraceSetting[], channels: string[], memories: StoredMemory[]): string {
  const own = memories.find((memory) => memory.trace === trace && memory.slot === slot)?.name ?? "";
  return own === "" ? `${nameOf(trace, traces, channels)} mem ${slot}` : own; // M1 is a marker
}

export const memoryDash = (slot: number): number[] => [[4, 4], [1.5, 3], [9, 4], [9, 3, 2, 3]][slot - 1];

export const math_signs: Record<string, string> = { "-": "−", "+": "+", "*": "×", "/": "÷" };

export interface TraceMath {
  op: string;
  trace: number;
  slot: number; // of its memory; 0: the trace itself
}

export function parseMath(math: string | undefined): TraceMath | null {
  const match = /^([-+*/])T(\d+)(?:M(\d))?$/.exec(math ?? "");
  return match === null ? null : { op: match[1], trace: Number(match[2]), slot: Number(match[3] ?? 0) };
}

/** `÷ S21 mem 1`, `− T2`; "" without one */
export function mathLabel(text: string | undefined, traces: TraceSetting[], channels: string[], memories: StoredMemory[] = []): string {
  const math = parseMath(text);
  if (math === null) {
    return "";
  }
  return `${math_signs[math.op]} ${math.slot === 0 ? nameOf(math.trace, traces, channels) : memoryName(math.trace, math.slot, traces, channels, memories)}`;
}

export function mathApplied(trace: TraceSetting | undefined, header: MeasureHeader | null): boolean {
  return (trace?.math ?? "") !== "" && header !== null && header.traces.some((entry) => entry.id === trace?.id && entry.math_reason === undefined);
}

export function drawnTraces(frame: DecodedFrame, traces: TraceSetting[], hidden: number[], channels: string[]): (LiveTrace & { name: string })[] {
  return liveTraces(frame.channels.map((channel) => channel.id), measureOfFrame(frame), channels)
    .filter((trace) => !hidden.includes(trace.id))
    .map((trace) => ({ ...trace, name: traceName(traces.find((held) => held.id === trace.id) ?? trace, channels) }));
}

export function traceOfMarker(frame: DecodedFrame | null, marker: MarkerSetting | undefined, traces: TraceSetting[], channels: string[], shown: string[]): LiveTrace | undefined {
  return frame === null || marker === undefined ? undefined : drawnTraces(frame, traces, [], channels).find((trace) => trace.id === markerTraceNo(marker, channels) && shown.includes(trace.source));
}

export interface DrawnMemory {
  id: number; // the trace's
  slot: number;
  source: string;
  name: string;
  frame: DecodedFrame;
}

/** A trace that shows its math is in another unit than its memory. */
export function drawnMemories(memories: StoredMemory[], frame: DecodedFrame, traces: TraceSetting[], channels: string[]): DrawnMemory[] {
  const header = measureOfFrame(frame);
  return memories.flatMap(({ trace: id, slot, frame: file, shown }) => {
    const trace = traces.find((candidate) => candidate.id === id);
    if (trace === undefined || !shown || file.channels.length === 0 || !sameAxis(file.header.x, frame.header.x) || mathApplied(trace, header)) {
      return [];
    }
    return [{ id, slot, source: trace.source, name: memoryName(id, slot, traces, channels, memories), frame: file }];
  });
}

/** Whether a marker sits on it. */
export const holds = (memory: Pick<DrawnMemory, "id" | "slot">, marker: MarkerSetting | undefined, channels: string[]): boolean =>
  marker !== undefined && marker.memory === memory.slot && markerTraceNo(marker, channels) === memory.id;

export const memoryTime = (file: DecodedFrame | undefined): string => (file === undefined ? "" : clockText(file.header.time));

export function markerTraceNo(marker: MarkerSetting, channels: string[]): number {
  return marker.channel === undefined || marker.channel === "" || !channels.includes(marker.channel) ? (marker.trace_no ?? 1) : baseNumber(marker.channel, channels);
}

export function setMarkerTrace(markers: MarkerSetting[], id: string, traceNo: number, memory: number): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, channel: undefined, trace_no: traceNo, memory: memory > 0 ? memory : undefined } : marker));
}

/** A trace that is off delivers no channel. */
export function offTraceSwitches(schema: SchemaJson | null, channels: string[]): SchemaParameter[] {
  if (!channels.some((channel) => /^trace\[\d+\]$/.test(channel))) {
    return [];
  }
  return (schema?.parameters ?? []).filter((parameter) => {
    const match = /^(trace\[\d+\])\.enabled$/.exec(parameter.id);
    return match !== null && !channels.includes(match[1]);
  });
}

export interface Unmeasured {
  channel: string;
  parameter: string;
  value: string;
}

/** The smallest set that keeps what is measured now, else the smallest one that has the new one. */
export function unmeasured(schema: SchemaJson | null, channels: string[]): Unmeasured[] {
  const parameter = (schema?.parameters ?? []).find((candidate) => candidate.tag === "vna.parameters");
  if (parameter === undefined || parameter.access === "read" || channels.length === 0 || !channels.every(isS)) {
    return [];
  }
  const sets = (parameter.choices ?? [])
    .map((choice) => ({ id: choice.id, has: (choice.tag_value ?? "").split(",").map((entry) => entry.trim()) }))
    .sort((a, b) => a.has.length - b.has.length);
  return s_parameters
    .filter((channel) => !channels.includes(channel))
    .flatMap((channel) => {
      const having = sets.filter((set) => set.has.includes(channel));
      const best = having.find((set) => channels.every((held) => set.has.includes(held))) ?? having[0];
      return best === undefined ? [] : [{ channel, parameter: parameter.id, value: best.id }];
    });
}

function choiceLabel(parameter: SchemaParameter | undefined, values: Record<string, JsonValue>): string {
  const value = parameter === undefined ? undefined : values[parameter.id];
  return typeof value !== "string" ? "" : (parameter?.choices?.find((choice) => choice.id === value)?.label ?? value);
}

/** The device's mode, count and detector where it has them, then what the server makes of it. */
export function traceSummary(trace: TraceSetting, traces: TraceSetting[], channels: string[], schema: SchemaJson | null, values: Record<string, JsonValue>, memories: StoredMemory[] = []): string {
  const parts: string[] = [];
  const own = (id: string): SchemaParameter | undefined => (schema?.parameters ?? []).find((parameter) => parameter.id === `${trace.source}.${id}`);
  const mode = isBase(trace, channels) ? own("mode") : undefined;
  if (mode !== undefined) {
    const label = choiceLabel(mode, values);
    const count = own("average_count");
    const averages = mode.choices?.find((choice) => choice.id === values[mode.id])?.tag_value === "average";
    parts.push(averages && count !== undefined && typeof values[count.id] === "number" ? `${label} ${values[count.id] as number}` : label);
  }
  if (isBase(trace, channels)) {
    parts.push(choiceLabel(detectorParameter(schema, trace.source), values));
  }
  const named = isS(trace.source) && !isBase(trace, channels) && modeWord(trace.mode, 0) !== ""; // the name says it
  if (!named && (mode === undefined || trace.mode !== "clear_write")) {
    const label = trace_modes.find((candidate) => candidate.id === trace.mode)?.label ?? trace.mode;
    parts.push(trace.mode === "average" ? `${label} ${trace.count ?? 10}` : label);
  }
  parts.push(mathLabel(trace.math, traces, channels, memories));
  if ((trace.offset ?? 0) !== 0) {
    parts.push(`${(trace.offset ?? 0) > 0 ? "+" : "−"}${Math.abs(trace.offset ?? 0)} dB`);
  }
  if ((trace.smoothing ?? 0) > 0) {
    parts.push(`smoothed ${trace.smoothing} %`);
  }
  return parts.filter((part) => part !== "").join(", ");
}

/** The same group delay aperture in the other unit: points either side of `step` Hz, or a width in Hz; without a frame (`step` 0) the defaults. */
export function apertureIn(unit: "pts" | "hz", value: number, step: number, span: number): number {
  if (unit === "hz") {
    return step > 0 ? 2 * value * step : span / 100;
  }
  return step > 0 ? Math.max(1, Math.round(value / (2 * step))) : 2;
}
