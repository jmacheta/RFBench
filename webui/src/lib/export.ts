/**
 * The tile exports: the CSV text of the frame on screen, the Touchstone text of a VNA frame and the file names of
 * both. Pure functions, no DOM; the picture is composed in `picture.ts`.
 */

import { devTraces, measureOfFrame, sameAxis, shownTraces, type MeasureHeader, type TraceSetting } from "./measure";
import { iqViewChannels } from "./iq";
import { axisValues, channelValues, frameToPlotData, overlaySelection, type PlotSeries } from "./plot";
import type { DecodedFrame } from "./protocol";
import type { JsonValue, SchemaJson } from "./panel";
import { buildLines, shownChannels, timeAxis, timeResponse, type Format } from "./vna";

/** One column of an export: its header cell and its values, one per point of the frame's x axis. */
export interface ExportColumn {
  header: string;
  values: ArrayLike<number>;
}

/** A column before its header cell is built: the name the plot gives the series, the unit the plot shows, the values. */
interface Column {
  name: string;
  unit: string;
  values: ArrayLike<number>;
  /** True when the values are the channel's own float32 data: they get their shortest round-trip text. */
  raw?: boolean;
}

/** Everything one tile's CSV needs: the frame on screen and what the tile draws of it. */
export interface CsvInput {
  frame: DecodedFrame;
  /** The device's display name, for the comment block. */
  device: string;
  /** The stream id, for the comment block and the file name. */
  stream: string;
  /** The tile's view id: `trace` for a spectrum tile, a `vna_*` id for a VNA tile. */
  view: string;
  /** The stream's channel ids. */
  channels: string[];
  /** The device schema, for the device traces; null before the schema arrives. */
  schema: SchemaJson | null;
  /** The layer-2 trace settings of the stream. */
  traces: TraceSetting[];
  /** The trace numbers the tiles do not draw. */
  hidden: number[];
  /** The shown memory slots' files; the ones whose x axis equals the frame's are drawn. */
  memories: { slot: string; frame: DecodedFrame }[];
  /** The tile's settings; the VNA views read the channel from it. */
  settings: Record<string, JsonValue>;
  /** The tile's phase unwrap switch. */
  unwrap: boolean;
  /** The time view's dB switch: the settings' mode is band-pass and the switch is on. */
  timeDb: boolean;
  /** The time view's distance switch: the x axis in metres from the server's distance grid. */
  timeDistance: boolean;
}

/**
 * The CSV text of one tile's export: a comment block naming the device, the stream, the frame's UTC time and the
 * settings its provenance carries, the header row, and one row per point — comma-separated, a `.` decimal point, no
 * thousands separator; a raw float32 value gets its shortest round-trip text, a computed one `String`'s.
 *
 * @param input the frame on screen and what the tile draws of it
 *
 * @return the CSV text
 */
export function tileCsvText(input: CsvInput): string {
  const x = xColumn(input);
  const columns = tileColumns(input);
  const lines: string[] = [`# device=${oneLine(input.device)}`, `# stream=${oneLine(input.stream)}`, `# time=${oneLine(input.frame.header.time)}`];
  for (const [id, value] of Object.entries(input.frame.header.provenance ?? {})) {
    lines.push(`# ${oneLine(id)}=${provenanceText(value)}`);
  }
  lines.push(...factLines(input.frame).map((line) => `# ${line}`));
  lines.push([x.header, ...columns.map(columnHeader)].join(","));
  for (let index = 0; index < x.values.length; ++index) {
    const cells = [numberText(x.values[index])];
    for (const column of columns) {
      cells.push(index < column.values.length ? (column.raw === true ? roundTripText(column.values[index]) : numberText(column.values[index])) : "");
    }
    lines.push(cells.join(","));
  }
  return `${lines.join("\n")}\n`;
}

/**
 * What was made of a frame, one `name=value` a line: a missing calibration, the measured traces, the markers, the limits
 * and the measurement.
 *
 * @param frame the frame on screen
 *
 * @return the lines
 */
export function factLines(frame: DecodedFrame): string[] {
  const header = measureOfFrame(frame);
  const point = (value: unknown): string => (typeof value === "object" && value !== null ? JSON.stringify(value) : String(value));
  return [
    ...(frame.header.uncalibrated ? ["uncalibrated=true"] : []),
    ...(header?.traces ?? []).map((trace) => `T${trace.id}=${trace.source}, ${trace.mode}${trace.mode === "average" ? `, ${Math.min(trace.count, trace.average_count)} of ${trace.average_count} sweeps` : ""}`),
    ...(header?.markers ?? []).map((marker) => `${marker.id}=${marker.found ? `${marker.trace || marker.channel}, x ${marker.x}, y ${point(marker.y)} ${marker.unit ?? ""}` : "not found"}`.trimEnd()),
    ...(header?.limits?.lines ?? []).map((line) => `${line.id}=${line.name === "" ? "" : `${line.name}, `}${line.passed === undefined ? line.reason : `${line.passed ? "pass" : "fail"}, worst margin ${line.worst_margin} ${line.unit ?? ""}`}`.trimEnd()),
    ...(header?.measurement != null ? [`measurement=${header.measurement.id}${header.measurement.value === undefined ? "" : `, ${header.measurement.value} ${header.measurement.unit ?? ""}`}`.trimEnd()] : []),
  ].map(oneLine);
}

/** The CSV columns of a tile's frame: the VNA views' or the spectrum overlay's. */
function tileColumns(input: CsvInput): Column[] {
  if (input.view.startsWith("iq_")) {
    return iqColumns(input);
  }
  return input.view.startsWith("vna_") ? vnaColumns(input) : spectrumColumns(input);
}

/** The CSV columns of a view of IQ: the channels it draws, a constellation's point as its I and Q. */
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

/**
 * The CSV plan of a tile's frame: the columns it gives, and — when it gives none — the reason the export has no data
 * columns, which the tile's disabled action names.
 *
 * @param input the frame on screen and what the tile draws of it
 *
 * @return the columns and the reason
 */
export function csvPlan(input: CsvInput): { columns: ExportColumn[]; reason: string | null } {
  const columns = tileColumns(input);
  return {
    columns: columns.map((column) => ({ header: columnHeader(column), values: column.values })),
    reason: columns.length === 0 ? noDataReason(input) : null,
  };
}

/** Why a frame's CSV has no data columns: the 2-D frame the plot skips, the time view without the transform, or the bare frame. */
function noDataReason(input: CsvInput): string {
  if (frameToPlotData(input.frame) === null) {
    return "the frame's channels are 2-D; the plot draws no data";
  }
  if (input.view === "vna_time" && (measureOfFrame(input.frame)?.time_domain ?? null) === null) {
    return "the time domain view draws no data without the server's transform";
  }
  return "the frame has no data columns";
}

/** The Touchstone a VNA frame gives: the file kind, the reason it has none, the reflection an `s1p` holds and the transmissions an `s1p` leaves out. */
export interface TouchstonePlan {
  kind: "s1p" | "s2p" | null;
  /** Why no kind fits — the channels the frame lacks, or the x axis that is not Hz; null when a kind fits. */
  reason: string | null;
  /** The reflection channel an `s1p` holds; "" for any other kind. */
  reflection: string;
  /** The transmission channels the frame carries that an `s1p` leaves out. */
  leftOut: string[];
}

/** The four S-parameter channels, in the Touchstone 1.1 s2p column order. */
const s_parameter_ids = ["s11", "s21", "s12", "s22"] as const;

/**
 * The Touchstone plan of a frame: `s2p` when it holds all four S-parameters on a Hz x axis, `s1p` when it holds one
 * reflection channel, else no kind and the reason — the channels it lacks, or the x axis that is not Hz. A `s1p`
 * leaves the frame's transmission channels out, and the plan names them.
 *
 * @param frame the frame on screen
 *
 * @return the plan
 */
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

/** The layer-2 settings an export reads the active processing from: the fields of `StreamSettings` that change the data. */
export interface ProcessingSettings {
  smoothing?: number;
  time_domain?: { gate?: { on?: boolean; start?: number; stop?: number } };
  memory_math?: string;
  traces?: { mode?: string; count?: number }[];
}

/**
 * The `!` header lines naming the processing active on a stream: the port extension and fixtures, the smoothing, the time gate, the memory math and the
 * averaging traces. The browser holds each frame after layer 2 — the processor's smoothing, time gate, memory math and
 * averaging may have changed the data — so a Touchstone says what went into it. A line appears exactly when its
 * processing is on.
 *
 * @param settings the stream's settings, as the UI holds and shows them
 * @param provenance the exported frame's provenance
 *
 * @return the `!` lines, empty when nothing processes
 */
export function processingLines(settings: ProcessingSettings, provenance: Record<string, unknown> = {}): string[] {
  const lines: string[] = [];
  // The port extension and the fixtures are named by the frame: an entry is there only when it went into the data.
  if (typeof provenance.port_extension === "string") {
    lines.push(`! port extension ${oneLine(provenance.port_extension)}`);
  }
  if (typeof provenance.fixtures === "string") {
    lines.push(`! fixtures ${oneLine(provenance.fixtures)}`);
  }
  const smoothing = settings.smoothing ?? 0;
  if (smoothing > 0) {
    lines.push(`! smoothing ${smoothing} %`);
  }
  const gate = settings.time_domain?.gate;
  if (gate !== undefined && gate.on === true && typeof gate.start === "number" && typeof gate.stop === "number") {
    lines.push(`! time gate ${gate.start}..${gate.stop} s`);
  }
  if (settings.memory_math !== undefined && settings.memory_math !== "") {
    lines.push(`! memory math ${settings.memory_math}`);
  }
  for (const trace of settings.traces ?? []) {
    if (trace.mode === "average" && typeof trace.count === "number") {
      lines.push(`! averaging ${trace.count}`);
    }
  }
  return lines;
}

/**
 * The Touchstone 1.1 text of a frame: a `!` comment naming the device and the time, the `!` lines naming the layer-2
 * processing the frame's data went through, the option line, and one line per frequency with the raw re and im of
 * every parameter in the file's column order — the frame's data as layer 2 delivered it, not the display format.
 *
 * @param frame the frame on screen
 * @param plan the frame's Touchstone plan
 * @param device the device's display name
 * @param processing the `!` lines of the active processing, from `processingLines`
 *
 * @return the Touchstone text
 */
export function touchstoneText(frame: DecodedFrame, plan: TouchstonePlan, device: string, processing: string[] = []): string {
  const ids: string[] = plan.kind === "s2p" ? [...s_parameter_ids] : [plan.reflection];
  const channels = ids.map((id) => frame.channels.find((channel) => channel.id === id && channel.complex) ?? null);
  const frequencies = axisValues(frame.header.x);
  const lines = [`! RFBench export, ${ids.map((id) => id.toUpperCase()).join(" ")}, device ${oneLine(device)}, time ${oneLine(frame.header.time)}`, ...(frame.header.uncalibrated ? ["! uncalibrated"] : []), ...processing, "# Hz S RI R 50"];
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

/**
 * The file name of an export: `<device>_<stream>_<yyyymmdd-hhmmss>.<ext>`, filesystem-safe — every run of
 * characters outside `[A-Za-z0-9._-]` in a name part reads as one `_`.
 *
 * @param device the device's display name
 * @param stream the stream id
 * @param time the frame's UTC time, ISO 8601
 * @param ext the file's extension without the dot
 *
 * @return the file name
 */
export function exportFileName(device: string, stream: string, time: string, ext: string): string {
  return `${safePart(device)}_${safePart(stream)}_${fileStamp(time)}.${ext}`;
}

/** One name part as the file holds it: unsafe runs collapse to a single `_`, the edges drop. */
function safePart(text: string): string {
  return text.replace(/[^A-Za-z0-9._-]+/g, "_").replace(/^_+/, "").replace(/_+$/, "");
}

/** An ISO 8601 UTC time as `yyyymmdd-hhmmss`; an unparseable time reads as zeros. */
function fileStamp(time: string): string {
  const date = new Date(time);
  if (Number.isNaN(date.getTime())) {
    return "00000000-000000";
  }
  const pad = (value: number): string => String(value).padStart(2, "0");
  return `${date.getUTCFullYear()}${pad(date.getUTCMonth() + 1)}${pad(date.getUTCDate())}-${pad(date.getUTCHours())}${pad(date.getUTCMinutes())}${pad(date.getUTCSeconds())}`;
}

/** The x column of the CSV: the frame's x axis, or the server's time or distance grid on a time-domain view. */
function xColumn(input: CsvInput): { header: string; values: number[] } {
  if (input.view.replace(/^vna_/, "") === "time") {
    const time = measureOfFrame(input.frame)?.time_domain ?? null;
    if (time !== null) {
      const shown = shownChannels(input.settings, input.channels, false, true);
      const values = timeAxis(time, shown[0] ?? "", input.timeDistance);
      return { header: input.timeDistance ? "distance_m" : "time_s", values: values.map((value) => (typeof value === "number" ? value : Number.NaN)) };
    }
  }
  const axis = input.frame.header.x;
  return { header: xHeader(axis.unit ?? ""), values: axisValues(axis) };
}

/**
 * The x column's header cell of an axis unit: `frequency_Hz`, `time_s`, `distance_m`, or `x_<unit>` for any other.
 *
 * @param unit the axis unit
 *
 * @return the header cell
 */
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

/**
 * The CSV columns of a spectrum tile: one per shown trace's delivered channel, named by the trace number the UI shows,
 * then the stream's raw channels the tile draws, then one per shown memory trace named by its slot — what the overlay
 * plot draws, minus the limit lines.
 */
function spectrumColumns(input: CsvInput): Column[] {
  const data = frameToPlotData(input.frame);
  if (data === null) {
    return []; // a 2-D frame is not plotted
  }
  const header = measureOfFrame(input.frame);
  const hiddenDev = new Set(
    devTraces(input.channels)
      .filter((dev) => input.hidden.includes(dev.number))
      .map((dev) => dev.channel),
  );
  const selection = overlaySelection(data, header, shownTraces(input.traces, input.hidden), hiddenDev, 1);
  const columns: Column[] = [];
  // A shown trace's column carries its trace number (T1, T2 …): two traces can share one source channel, and their
  // delivered channels then carry that channel's id alike.
  selection.traceIds.forEach((id, index) => {
    const series = selection.series[index];
    columns.push({ name: `T${id}`, unit: series.unit, values: series.values, raw: series.raw });
  });
  const named = (series: PlotSeries): Column => ({ name: series.id, unit: series.unit, values: series.values, raw: series.raw });
  columns.push(...selection.series.slice(selection.traceIds.length).map(named));
  if (!mathApplied(header)) {
    for (const memory of drawnMemories(input.frame, input.memories)) {
      const channel = memory.frame.channels[0];
      if (channel !== undefined) {
        columns.push({ name: memory.slot, unit: channel.unit, values: channelValues(channel), raw: !channel.complex });
      }
    }
  }
  return columns;
}

/**
 * The CSV columns of a VNA tile: the shown channels in the view's format, and the shown memories at the tile's
 * channel's format — the lines the view draws, headed by their name and unit.
 */
function vnaColumns(input: CsvInput): Column[] {
  const format = input.view.replace(/^vna_/, "");
  const header = measureOfFrame(input.frame);
  if (format === "smith" || format === "polar") {
    // The Γ-plane charts draw the raw complex channel: its re and im are the columns.
    return planeColumns(input, shownChannels(input.settings, input.channels, false, false)[0] ?? "");
  }
  if (format === "time") {
    return timeColumns(input);
  }
  const shown = shownChannels(input.settings, input.channels, format === "magphase" || format === "delay", format !== "magphase");
  const hz = axisValues(input.frame.header.x);
  const columns: Column[] = [];
  for (const line of buildLines(input.frame, hz, format as Format, shown, input.unwrap, header?.delay ?? null, header?.unwrap ?? null)) {
    columns.push({ name: line.name, unit: line.unit, values: line.values });
  }
  if (!mathApplied(header)) {
    // The view draws the memories at its tile's channel's format only, named by their slot.
    const tile = shown[0] ?? "";
    for (const memory of drawnMemories(input.frame, input.memories)) {
      const memoryHeader = measureOfFrame(memory.frame);
      for (const line of buildLines(memory.frame, hz, format as Format, [tile], input.unwrap, memoryHeader?.delay ?? null, memoryHeader?.unwrap ?? null)) {
        columns.push({ name: `${memory.slot} ${line.name}`, unit: line.unit, values: line.values });
      }
    }
  }
  return columns;
}

/** The columns of a Γ-plane chart: the raw re and im of the channel, and of the first shown memory's same channel. */
function planeColumns(input: CsvInput, channel: string): Column[] {
  const header = measureOfFrame(input.frame);
  const columns: Column[] = [];
  const live = input.frame.channels.find((candidate) => candidate.id === channel && candidate.complex);
  if (live !== undefined) {
    columns.push(...planeColumn(live.values, channel.toUpperCase()));
  }
  if (!mathApplied(header)) {
    // The chart draws its first shown memory whose axis matches — and nothing when that memory lacks the channel.
    const memory = drawnMemories(input.frame, input.memories)[0];
    const found = memory?.frame.channels.find((candidate) => candidate.id === channel && candidate.complex);
    if (memory !== undefined && found !== undefined) {
      columns.push(...planeColumn(found.values, `${memory.slot} ${channel.toUpperCase()}`));
    }
  }
  return columns;
}

/** The re and im of a complex channel as two columns. */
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

/** The columns of the time domain view: the server's response of every shown channel; none without the transform. */
function timeColumns(input: CsvInput): Column[] {
  const time = measureOfFrame(input.frame)?.time_domain ?? null;
  if (time === null) {
    return []; // the view draws nothing without the server's transform
  }
  const shown = shownChannels(input.settings, input.channels, false, true);
  return shown.flatMap((id) => (time.channels[id] === undefined ? [] : [{ name: id.toUpperCase(), unit: input.timeDb ? "dB" : "", values: timeResponse(time, id, input.timeDb) }]));
}

/** Whether the frame carries an applied memory math: the plot scales to its result and draws no memory. */
function mathApplied(header: MeasureHeader | null): boolean {
  return header?.memory_math != null && header.memory_math.reason === "";
}

/** The shown memories whose x axis equals the frame's — the ones the plot draws beside the live trace. */
function drawnMemories(frame: DecodedFrame, memories: { slot: string; frame: DecodedFrame }[]): { slot: string; frame: DecodedFrame }[] {
  return memories.filter((memory) => sameAxis(memory.frame.header.x, frame.header.x));
}

/** The header cell of one column: `<name>_<unit>`, the unit left out when the plot shows none; the degree sign reads as `deg`. */
function columnHeader(column: Column): string {
  const word = column.unit === "°" ? "deg" : column.unit;
  return word === "" ? column.name : `${column.name}_${word}`;
}

/** A computed number as the exports hold it: `String`, the shortest text that reads back as the same float64. */
function numberText(value: number): string {
  return String(value);
}

/**
 * A raw float32 value as the shortest text that reads back as the same float32: the precision grows from one
 * significant digit until `Math.fround` of the text equals the value, written in plain notation where JavaScript does. A value no precision up to nine reaches falls
 * back to `String`.
 */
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

/** One raw value of a column as a cell: its shortest round-trip text, or `NaN` past the column's end. */
function cellText(values: ArrayLike<number>, index: number): string {
  return index < values.length ? roundTripText(values[index]) : "NaN";
}

/** One provenance value as the comment block holds it: a number plain, a string as it is on one line, anything else as JSON. */
function provenanceText(value: unknown): string {
  if (typeof value === "number" || typeof value === "string" || typeof value === "boolean") {
    return oneLine(String(value));
  }
  return JSON.stringify(value);
}

/** A comment value on one line: a newline would end the comment and corrupt the block. */
function oneLine(text: string): string {
  return text.replaceAll("\r", " ").replaceAll("\n", " ");
}