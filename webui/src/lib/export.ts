import { measureOfFrame, type TraceSetting } from "./measure";
import { iqViewChannels } from "./iq";
import { axisValues, channelValues, frameToPlotData } from "./plot";
import type { DecodedFrame } from "./protocol";
import type { JsonValue } from "./panel";
import { drawnMemories, drawnTraces, isBase, mathLabel, type DrawnMemory, type StoredMemory } from "./traces";
import { buildLines, memoryLines, referenceOhm, tileChannels, timeAxis, timeResponse, type Format } from "./vna";

export interface ExportColumn {
  header: string;
  values: ArrayLike<number>;
}

interface Column {
  name: string;
  unit: string;
  values: ArrayLike<number>;
  /** The channel's own float32 data get their shortest round-trip text. */
  raw?: boolean;
}

export interface CsvInput {
  frame: DecodedFrame;
  device: string;
  stream: string;
  /** `trace` for a spectrum tile, a `vna_*` id for a VNA tile. */
  view: string;
  channels: string[];
  traces: TraceSetting[];
  /** trace numbers */
  hidden: number[];
  memories: StoredMemory[];
  settings: Record<string, JsonValue>;
  unwrap: boolean;
  /** Set only for a band-pass response. */
  timeDb: boolean;
  timeDistance: boolean;
}

/** Comma-separated, a `.` decimal point, LF line ends. */
export function tileCsvText(input: CsvInput): string {
  const x = xColumn(input);
  const columns = tileColumns(input);
  const lines: string[] = [`# device=${oneLine(input.device)}`, `# stream=${oneLine(input.stream)}`, `# time=${oneLine(input.frame.header.time)}`];
  for (const [id, value] of Object.entries(input.frame.header.provenance ?? {})) {
    lines.push(`# ${oneLine(id)}=${provenanceText(value)}`);
  }
  lines.push(...factLines(input.frame).map((line) => `# ${line}`));
  lines.push([x.header, ...columns.map(columnHeader)].map(csvCell).join(","));
  for (let index = 0; index < x.values.length; ++index) {
    const cells = [numberText(x.values[index])];
    for (const column of columns) {
      cells.push(index < column.values.length ? (column.raw === true ? roundTripText(column.values[index]) : numberText(column.values[index])) : "");
    }
    lines.push(cells.join(","));
  }
  return `${lines.join("\n")}\n`;
}

export function factLines(frame: DecodedFrame): string[] {
  const header = measureOfFrame(frame);
  const point = (value: unknown): string => (typeof value === "object" && value !== null ? JSON.stringify(value) : String(value));
  return [
    ...(frame.header.uncalibrated ? ["uncalibrated=true"] : []),
    ...(header?.traces ?? []).map((trace) => `T${trace.id}=${trace.source}, ${trace.mode}${trace.mode === "average" ? `, ${Math.min(trace.count, trace.average_count)} of ${trace.average_count} sweeps` : ""}`),
    ...(header?.markers ?? []).map((marker) => `${marker.id}=${marker.found ? `${marker.channel}${marker.memory === undefined ? "" : ` mem ${marker.memory}`}, x ${marker.x}, y ${point(marker.y)} ${marker.unit ?? ""}` : "not found"}`.trimEnd()),
    ...(header?.limits?.lines ?? []).map((line) => `${line.id}=${line.name === "" ? "" : `${line.name}, `}${line.passed === undefined ? line.reason : `${line.passed ? "pass" : "fail"}, worst margin ${line.worst_margin} ${line.unit ?? ""}`}`.trimEnd()),
    ...(header?.measurement != null ? [`measurement=${header.measurement.id}${header.measurement.value === undefined ? "" : `, ${header.measurement.value} ${header.measurement.unit ?? ""}`}`.trimEnd()] : []),
  ].map(oneLine);
}

function tileColumns(input: CsvInput): Column[] {
  if (input.view.startsWith("iq_")) {
    return iqColumns(input);
  }
  return input.view.startsWith("vna_") ? vnaColumns(input) : spectrumColumns(input);
}

function iqColumns(input: CsvInput): Column[] {
  const wanted = iqViewChannels(input.view, input.settings);
  return input.frame.channels.flatMap((channel) => {
    if (channel.complex) {
      const part = (offset: number): Float32Array => channel.values.filter((_value, index) => index % 2 === offset);
      return [
        { name: "i", unit: channel.unit, values: part(0), raw: true },
        { name: "q", unit: channel.unit, values: part(1), raw: true },
      ];
    }
    return wanted.includes(channel.id) ? [{ name: channel.id, unit: channel.unit, values: channel.values, raw: true }] : [];
  });
}

export function csvPlan(input: CsvInput): { columns: ExportColumn[]; reason: string | null } {
  const columns = tileColumns(input);
  return {
    columns: columns.map((column) => ({ header: columnHeader(column), values: column.values })),
    reason: columns.length === 0 ? noDataReason(input) : null,
  };
}

function noDataReason(input: CsvInput): string {
  if (frameToPlotData(input.frame) === null) {
    return "the frame's channels are 2-D; the plot draws no data";
  }
  if (input.view === "vna_time" && (measureOfFrame(input.frame)?.time_domain ?? null) === null) {
    return "the time domain view draws no data without the server's transform";
  }
  return "the frame has no data columns";
}

export interface TouchstonePlan {
  kind: "s1p" | "s2p" | null;
  /** null when a kind fits */
  reason: string | null;
  /** The channel an `s1p` holds; "" for any other kind. */
  reflection: string;
  /** The transmissions an `s1p` leaves out. */
  leftOut: string[];
}

/** The Touchstone 1.1 s2p column order. */
const s_parameter_ids = ["s11", "s21", "s12", "s22"] as const;

export function touchstonePlan(frame: DecodedFrame): TouchstonePlan {
  const unit = frame.header.x.unit ?? "";
  if (unit !== "Hz") {
    return { kind: null, reason: `Touchstone needs a frequency axis in Hz; the frame's x is ${unit === "" ? "unitless" : unit}`, reflection: "", leftOut: [] };
  }
  const present = new Set(frame.channels.filter((channel) => channel.complex && /^s[12][12]$/.test(channel.id)).map((channel) => channel.id));
  const missing = s_parameter_ids.filter((id) => !present.has(id));
  if (missing.length === 0) {
    return { kind: "s2p", reason: null, reflection: "", leftOut: [] };
  }
  const reflections = (["s11", "s22"] as const).filter((id) => present.has(id));
  if (reflections.length === 1) {
    return { kind: "s1p", reason: null, reflection: reflections[0], leftOut: (["s21", "s12"] as const).filter((id) => present.has(id)) };
  }
  return { kind: null, reason: `Touchstone needs one reflection channel or all four S-parameters; the frame lacks ${missing.join(", ")}`, reflection: "", leftOut: [] };
}

export interface ProcessingSettings {
  time_domain?: { gate?: { on?: boolean; start?: number; stop?: number } };
  traces?: TraceSetting[];
}

export function processingLines(settings: ProcessingSettings, provenance: Record<string, unknown> = {}, channels: string[] = []): string[] {
  const lines: string[] = [];
  // An entry is there only when it went into the data.
  if (typeof provenance.port_extension === "string") {
    lines.push(`! port extension ${oneLine(provenance.port_extension)}`);
  }
  if (typeof provenance.fixtures === "string") {
    lines.push(`! fixtures ${oneLine(provenance.fixtures)}`);
  }
  const gate = settings.time_domain?.gate;
  if (gate !== undefined && gate.on === true && typeof gate.start === "number" && typeof gate.stop === "number") {
    lines.push(`! time gate ${gate.start}..${gate.stop} s`);
  }
  const traces = settings.traces ?? [];
  for (const trace of traces.filter((candidate) => channels.includes(candidate.source) && isBase(candidate, channels))) {
    const name = trace.source.toUpperCase();
    const made = [
      ...(trace.mode === "clear_write" ? [] : [trace.mode === "average" ? `averaging ${trace.count}` : trace.mode]),
      ...((trace.math ?? "") === "" ? [] : [`math ${mathLabel(trace.math, traces, channels)}`]),
      ...((trace.offset ?? 0) === 0 ? [] : [`offset ${trace.offset} dB`]),
      ...((trace.smoothing ?? 0) === 0 ? [] : [`smoothing ${trace.smoothing} %`]),
    ];
    if (made.length > 0) {
      lines.push(`! ${name} ${made.join(", ")}`);
    }
  }
  return lines;
}

/** The data after layer 2's processing, not in the display format. */
export function touchstoneText(frame: DecodedFrame, plan: TouchstonePlan, device: string, processing: string[] = []): string {
  const ids: string[] = plan.kind === "s2p" ? [...s_parameter_ids] : [plan.reflection];
  const channels = ids.map((id) => frame.channels.find((channel) => channel.id === id && channel.complex) ?? null);
  const frequencies = axisValues(frame.header.x);
  const lines = [`! RFBench export, ${ids.map((id) => id.toUpperCase()).join(" ")}, device ${oneLine(device)}, time ${oneLine(frame.header.time)}`, ...(frame.header.uncalibrated ? ["! uncalibrated"] : []), ...processing, `# Hz S RI R ${referenceOhm(frame.header)}`];
  for (let index = 0; index < frequencies.length; ++index) {
    const cells = [numberText(frequencies[index])];
    for (const channel of channels) {
      cells.push(channel === null ? "NaN" : cellText(channel.values, 2 * index));
      cells.push(channel === null ? "NaN" : cellText(channel.values, 2 * index + 1));
    }
    lines.push(cells.join(" "));
  }
  return `${lines.join("\n")}\n`;
}

export function exportFileName(device: string, stream: string, time: string, ext: string): string {
  return `${safePart(device)}_${safePart(stream)}_${fileStamp(time)}.${ext}`;
}

function safePart(text: string): string {
  return text.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+/, "").replace(/_+$/, "");
}

/** An unparseable time reads as zeros. */
export function fileStamp(time: string): string {
  const date = new Date(time);
  if (Number.isNaN(date.getTime())) {
    return "00000000-000000";
  }
  const pad = (value: number): string => String(value).padStart(2, "0");
  return `${date.getUTCFullYear()}${pad(date.getUTCMonth() + 1)}${pad(date.getUTCDate())}-${pad(date.getUTCHours())}${pad(date.getUTCMinutes())}${pad(date.getUTCSeconds())}`;
}

function xColumn(input: CsvInput): { header: string; values: number[] } {
  if (input.view.replace(/^vna_/, "") === "time") {
    const time = measureOfFrame(input.frame)?.time_domain ?? null;
    if (time !== null) {
      const shown = tileChannels(input.view, input.settings, input.channels);
      const values = timeAxis(time, shown[0] ?? "", input.timeDistance);
      return { header: input.timeDistance ? "distance_m" : "time_s", values: values.map((value) => (typeof value === "number" ? value : Number.NaN)) };
    }
  }
  const axis = input.frame.header.x;
  return { header: xHeader(axis.unit ?? ""), values: axisValues(axis) };
}

export function xHeader(unit: string): string {
  if (unit === "Hz") {
    return "frequency_Hz";
  }
  if (unit === "s") {
    return "time_s";
  }
  if (unit === "m") {
    return "distance_m";
  }
  return unit === "" ? "x" : `x_${unit}`;
}

const liveOf = (input: CsvInput, sources?: string[]) => drawnTraces(input.frame, input.traces, input.hidden, input.channels).filter((trace) => sources === undefined || sources.includes(trace.source));
const memoriesOf = (input: CsvInput, sources?: string[]): DrawnMemory[] =>
  drawnMemories(input.memories, input.frame, input.traces, input.channels).filter((memory) => sources === undefined || sources.includes(memory.source));

function spectrumColumns(input: CsvInput): Column[] {
  const data = frameToPlotData(input.frame);
  if (data === null) {
    return []; // a 2-D frame is not plotted
  }
  return [
    ...liveOf(input).map(({ name, index }) => ({ name, unit: data.series[index].unit, values: data.series[index].values, raw: data.series[index].raw })),
    ...memoriesOf(input).map(({ name, frame }) => ({ name, unit: frame.channels[0].unit, values: channelValues(frame.channels[0]), raw: !frame.channels[0].complex })),
  ];
}

function vnaColumns(input: CsvInput): Column[] {
  const format = input.view.replace(/^vna_/, "");
  const header = measureOfFrame(input.frame);
  if (format === "smith" || format === "polar") {
    return planeColumns(input, tileChannels(input.view, input.settings, input.channels)[0] ?? "");
  }
  if (format === "time") {
    return timeColumns(input);
  }
  const shown = tileChannels(input.view, input.settings, input.channels);
  const lines = [
    ...buildLines(input.frame, format as Format, liveOf(input, shown), input.unwrap, header?.delay ?? null, header?.unwrap ?? null),
    ...memoriesOf(input, shown).flatMap((memory) => memoryLines(memory, format as Format, input.unwrap)),
  ];
  return lines.map((line) => ({ name: line.name, unit: line.unit, values: line.values }));
}

function planeColumns(input: CsvInput, channel: string): Column[] {
  return [
    ...liveOf(input, [channel]).map(({ name, index }) => ({ name, held: input.frame.channels[index] })),
    ...memoriesOf(input, [channel]).map(({ name, frame }) => ({ name, held: frame.channels[0] })),
  ].flatMap(({ name, held }) => (held.complex ? planeColumn(held.values, name) : []));
}

function planeColumn(values: ArrayLike<number>, name: string): Column[] {
  const re = new Float64Array(values.length / 2);
  const im = new Float64Array(values.length / 2);
  for (let index = 0; index < re.length; ++index) {
    re[index] = values[2 * index];
    im[index] = values[2 * index + 1];
  }
  return [
    { name: `${name}_re`, unit: "", values: re, raw: true },
    { name: `${name}_im`, unit: "", values: im, raw: true },
  ];
}

function timeColumns(input: CsvInput): Column[] {
  const time = measureOfFrame(input.frame)?.time_domain ?? null;
  if (time === null) {
    return []; // the view draws nothing without the server's transform
  }
  const shown = tileChannels(input.view, input.settings, input.channels);
  return liveOf(input, shown).flatMap(({ name, index }) => (time.channels[index] == null ? [] : [{ name, unit: input.timeDb ? "dB" : "", values: timeResponse(time, index, input.timeDb) }]));
}

/** The degree sign reads as `deg`. */
function columnHeader(column: Column): string {
  const word = column.unit === "°" ? "deg" : column.unit;
  return word === "" ? column.name : `${column.name}_${word}`;
}

/** RFC 4180: a memory's name may hold the separator. */
function csvCell(text: string): string {
  return /[",\r\n]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text;
}

function numberText(value: number): string {
  return String(value);
}

/** The precision grows until `Math.fround` of the text equals the value. */
function roundTripText(value: number): string {
  if (!Number.isFinite(value)) {
    return String(value);
  }
  for (let digits = 1; digits <= 9; ++digits) {
    const text = value.toPrecision(digits);
    if (Math.fround(Number(text)) === value) {
      return String(Number(text));
    }
  }
  return String(value);
}

function cellText(values: ArrayLike<number>, index: number): string {
  return index < values.length ? roundTripText(values[index]) : "NaN";
}

function provenanceText(value: unknown): string {
  if (typeof value === "number" || typeof value === "string" || typeof value === "boolean") {
    return oneLine(String(value));
  }
  return JSON.stringify(value);
}

/** A newline would end the comment and corrupt the block. */
function oneLine(text: string): string {
  return text.replaceAll("\r", " ").replaceAll("\n", " ");
}