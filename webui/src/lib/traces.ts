/** Every channel has a trace of its own, whose number stays when other channels come and go; further ones derive from them. */

import { clockOf, detectorParameter, measureOfFrame, sameAxis, trace_modes, type MarkerSetting, type MeasureHeader, type TraceMode, type TraceSetting } from "./measure";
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

/** `÷ memory`, `− T2`, `+ T2` */
export function mathLabel(math: string, complex: boolean, name: (id: number) => string): string {
  if (math === "") {
    return "None";
  }
  const sum = math.startsWith("+");
  const target = math === "MEM" ? "memory" : name(Number.parseInt(math.replace(/^\+?T/, ""), 10));
  return `${sum ? "+" : complex ? "÷" : "−"} ${target}`;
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
  id: number;
  source: string;
  name: string;
  frame: DecodedFrame;
}

/** A trace that shows its math is in another unit than its memory. */
export function drawnMemories(files: Record<number, DecodedFrame | undefined>, shown: number[], frame: DecodedFrame, traces: TraceSetting[], channels: string[]): DrawnMemory[] {
  const header = measureOfFrame(frame);
  return traces.flatMap((trace) => {
    const file = files[trace.id];
    if (file === undefined || file.channels.length === 0 || !shown.includes(trace.id) || !sameAxis(file.header.x, frame.header.x) || mathApplied(trace, header)) {
      return [];
    }
    return [{ id: trace.id, source: trace.source, name: `${traceName(trace, channels)} mem`, frame: file }];
  });
}

export const memoryTime = (file: DecodedFrame | undefined): string => (file === undefined ? "" : clockOf(file));

export function markerTraceNo(marker: MarkerSetting, channels: string[]): number {
  return marker.channel === undefined || marker.channel === "" || !channels.includes(marker.channel) ? (marker.trace_no ?? 1) : baseNumber(marker.channel, channels);
}

export function setMarkerTrace(markers: MarkerSetting[], id: string, traceNo: number, memory: boolean): MarkerSetting[] {
  return markers.map((marker) => (marker.id === id ? { ...marker, channel: undefined, trace_no: traceNo, memory: memory ? true : undefined } : marker));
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
export function traceSummary(trace: TraceSetting, traces: TraceSetting[], channels: string[], schema: SchemaJson | null, values: Record<string, JsonValue>): string {
  const parts: string[] = [];
  const own = (id: string): SchemaParameter | undefined => (schema?.parameters ?? []).find((parameter) => parameter.id === `${trace.source}.${id}`);
  const mode = isBase(trace, channels) ? own("mode") : undefined;
  if (mode !== undefined) {
    const label = choiceLabel(mode, values);
    const count = own("average_count");
    parts.push(label === "Average" && count !== undefined && typeof values[count.id] === "number" ? `${label} ${values[count.id] as number}` : label);
  }
  if (isBase(trace, channels)) {
    parts.push(choiceLabel(detectorParameter(schema, trace.source), values));
  }
  const named = isS(trace.source) && !isBase(trace, channels) && modeWord(trace.mode, 0) !== ""; // the name says it
  if (!named && (mode === undefined || trace.mode !== "clear_write")) {
    const label = trace_modes.find((candidate) => candidate.id === trace.mode)?.label ?? trace.mode;
    parts.push(trace.mode === "average" ? `${label} ${trace.count ?? 10}` : label);
  }
  if ((trace.math ?? "") !== "") {
    parts.push(mathLabel(trace.math ?? "", isS(trace.source), (id) => nameOf(id, traces, channels)));
  }
  if ((trace.smoothing ?? 0) > 0) {
    parts.push(`smoothed ${trace.smoothing} %`);
  }
  return parts.filter((part) => part !== "").join(", ");
}
