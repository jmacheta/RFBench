/** Measurements as `measure.methods` describes them and the `measure` header reports them. */

import type { DataKind } from "./data_kind";
import type { LimitState } from "./plot";
import { fieldParts, fixedParts, formatParts, isLog, joined as partsText, levelParts, numberText, readoutParts, readoutText, type ValueParts } from "./format";
import type { HeldSettings, MeasureHeader, TraceMode, TraceSetting } from "./measure";

export type FieldUnit = "x" | "hz" | "s" | "m" | "percent" | "db" | "level" | "";
export type Cell = number | string | boolean;
export type TableRow = Record<string, Cell>;
export type FieldValue = Cell | TableRow[];
export type Fields = Record<string, FieldValue>;

/** `default`, or a place in the span, or a share of its width. */
export interface DefaultSpec {
  default?: unknown;
  default_at?: number;
  default_width?: number;
}

export interface Field extends DefaultSpec {
  id: string;
  label: string;
  kind: "number" | "integer" | "choice" | "boolean" | "table" | "text"; // "text": only in the tables of a run's profile
  unit?: FieldUnit;
  min?: number;
  max?: number;
  above?: number;
  optional?: boolean;
  role?: string; // "window_start", "window_stop" or "carrier"
  when?: { field: string; value: string };
  options?: { value: string; label: string }[];
  columns?: Field[];
  more?: boolean; // a column a table shows only on demand
  min_rows?: number;
  max_rows?: number;
}

export interface MeasurementMethod {
  id: string;
  label: string;
  group: "measure" | "standards";
  data: DataKind[];
  average?: boolean; // picking it turns a clear/write trace to average
  fields: Field[];
}

export interface MeasurementSetting {
  id: string;
  fields: Fields;
}

export interface ResultRow {
  id: string;
  label: string;
  unit: string;
  reason: string; // why there is no value
  x?: number;
  x_unit?: string;
  value?: number;
  bound?: "min" | "max";
  limit?: number;
  margin?: number; // dB, or the row's unit where that is Hz or s
  passed?: boolean;
  state?: LimitState; // with `passed`
}

export interface Art {
  bands?: { from: number; to: number }[];
  lines?: { x: number }[];
  levels?: { y: number }[];
  limits?: { from: number; to: number; y: number; y2?: number; state?: LimitState }[];
  marks?: { x: number; y: number; label: string }[];
}

export interface Measurement {
  id: string;
  label: string;
  unit: string;
  value?: number;
  bound?: "min" | "max";
  reason?: string; // why there is no value
  passed?: boolean;
  warnings: string[];
  unsuited_detector?: boolean; // a noise density wants another detector
  rows: ResultRow[];
  art: Art;
  curve?: { x: number; y: number }[];
}

/** In the frame's x unit. */
export interface Span {
  start: number;
  stop: number;
}

export function measurementsFor(methods: MeasurementMethod[], kind: DataKind): MeasurementMethod[] {
  return methods.filter((method) => method.data.includes(kind));
}

function defaultValue(spec: DefaultSpec, span: Span): FieldValue | undefined {
  const width = span.stop - span.start;
  if (spec.default_at !== undefined) {
    return span.start + spec.default_at * width;
  }
  if (spec.default_width !== undefined) {
    return spec.default_width * width;
  }
  return spec.default as FieldValue | undefined;
}

/** Whether a column says something in this row: `when` names another column and its value. */
export function columnApplies(table: Field, row: TableRow, column: Field): boolean {
  const { when } = column;
  return when === undefined || (row[when.field] ?? table.columns?.find((other) => other.id === when.field)?.default) === when.value;
}

/** `specs` override the columns' own defaults. */
function newRow(table: Field, span: Span, specs: Record<string, DefaultSpec> = {}): TableRow {
  return Object.fromEntries(
    (table.columns ?? []).flatMap((column) => {
      const value = defaultValue(specs[column.id] ?? column, span);
      return value === undefined ? [] : [[column.id, value as Cell]];
    }),
  );
}

function tableDefault(table: Field, span: Span): TableRow[] {
  return ((table.default ?? []) as Record<string, DefaultSpec>[]).map((specs) => newRow(table, span, specs));
}

/** The next row: ranges go on outwards at the last one's width, an offset in Hz a decade further. */
export function nextRow(table: Field, rows: TableRow[], span: Span): TableRow {
  const last = rows.at(-1);
  if (last === undefined) {
    return newRow(table, span, (table.default as Record<string, DefaultSpec>[] | undefined)?.[0]);
  }
  if (typeof last.start === "number" && typeof last.stop === "number") {
    return { ...last, start: last.stop, stop: 2 * last.stop - last.start };
  }
  const decades = (table.columns ?? []).some((column) => column.id === "offset" && column.unit === "hz");
  return decades ? { ...last, offset: (last.offset as number) * 10 } : { ...last };
}

/** Whether the method lays bands beside the channel window. */
const hasNeighbours = (method: MeasurementMethod): boolean => method.fields.some((field) => field.default_width !== undefined || field.columns?.some((column) => column.default_width !== undefined));

const byRole = (method: MeasurementMethod | undefined, setting: MeasurementSetting | undefined, role: string): number | undefined => {
  const field = method?.fields.find((candidate) => candidate.role === role);
  const value = field === undefined ? undefined : setting?.fields[field.id];
  return typeof value === "number" ? value : undefined;
};

/**
 * The defaults of `method` over `span`. The channel window and the carrier of the measurement before are kept, the window only
 * when it (and the bands beside it) fit into the span.
 */
export function newSetting(method: MeasurementMethod, span: Span, held?: MeasurementSetting, heldMethod?: MeasurementMethod): MeasurementSetting {
  const fields: Fields = {};
  for (const field of method.fields) {
    const value = field.kind === "table" ? tableDefault(field, span) : defaultValue(field, span);
    if (value !== undefined) {
      fields[field.id] = value;
    }
  }
  const [start, stop, carrier] = ["window_start", "window_stop", "carrier"].map((role) => byRole(heldMethod, held, role));
  const room = start !== undefined && stop !== undefined && hasNeighbours(method) ? stop - start : 0;
  const windowFits = start !== undefined && stop !== undefined && stop > start && start - room >= span.start && stop + room <= span.stop;
  for (const field of method.fields) {
    if (field.role === "window_start" && windowFits) {
      fields[field.id] = start;
    } else if (field.role === "window_stop" && windowFits) {
      fields[field.id] = stop;
    } else if (field.role === "carrier" && carrier !== undefined && carrier >= span.start && carrier <= span.stop) {
      fields[field.id] = carrier;
    }
  }
  return { id: method.id, fields };
}

/** Whether `field` shows with these values. */
export function fieldShown(method: MeasurementMethod, field: Field, values: Fields): boolean {
  if (field.when === undefined) {
    return true;
  }
  const other = method.fields.find((candidate) => candidate.id === field.when!.field);
  return (values[field.when.field] ?? other?.default) === field.when.value;
}

/**
 * The trace mode that goes with a change of the measurement to `id`: the measured trace goes to average for one that wants it,
 * and back to clear/write after it, unless its mode was changed in between.
 */
export function averagedTrace(methods: MeasurementMethod[], settings: HeldSettings, id: string | undefined): Partial<HeldSettings> {
  const wants = (other: string | undefined): boolean => methods.some((method) => method.id === other && method.average === true);
  const set = (number: number, mode: TraceMode): TraceSetting[] => settings.traces.map((trace) => (trace.id === number ? { ...trace, mode } : trace));
  if (wants(id) === wants(settings.measurement?.id)) {
    return {};
  }
  if (wants(id)) {
    const measured = settings.traces.find((trace) => trace.mode !== "blank");
    return measured?.mode === "clear_write" ? { traces: set(measured.id, "average"), raised: measured.id } : {};
  }
  const raised = settings.traces.find((trace) => trace.id === settings.raised);
  return raised?.mode === "average" ? { traces: set(raised.id, "clear_write"), raised: undefined } : { raised: undefined };
}

/** nlohmann writes null where a level would be −inf. */
function withoutNulls<T extends object>(object: T): T {
  return Object.fromEntries(Object.entries(object).filter(([, value]) => value !== null)) as T;
}

export function measurementOf(header: Pick<MeasureHeader, "measurement"> | null | undefined): Measurement | null {
  const measurement = header?.measurement;
  if (measurement === null || measurement === undefined) {
    return null;
  }
  return { ...withoutNulls(measurement), rows: (measurement.rows ?? []).map(withoutNulls), warnings: measurement.warnings ?? [], art: measurement.art ?? {} };
}

const signs: Record<string, string> = { min: "≥ ", max: "≤ " };
const sign = (bound: string | undefined): string => signs[bound ?? ""] ?? "";

/** A level, a percentage, an angle or a ratio; null for the rest. */
function plainParts(value: number, unit: string): ValueParts | null {
  if (isLog(unit)) {
    return levelParts(value, unit);
  }
  if (unit === "" && Number.isInteger(value)) {
    return formatParts(value, unit); // a count
  }
  return unit === "%" || unit === "°" || unit === "" ? fixedParts(value, unit, unit === "" ? 4 : 3) : null;
}

/** A value in the frame's x unit has the decimals the point spacing carries. */
function quantity(value: number, unit: string, xUnit = "", step = 0): string {
  const plain = plainParts(value, unit);
  if (plain !== null) {
    return unit === "°" ? `${plain.mantissa}°` : partsText(plain);
  }
  return unit === xUnit ? readoutText(value, unit, step) : partsText(fixedParts(value, unit, 4));
}

export const verdictOf = (passed: boolean | undefined): "PASS" | "FAIL" | "" => (passed === undefined ? "" : passed ? "PASS" : "FAIL");

const marginNumber = (value: number): string => numberText(value.toFixed(1));

/** Whether the headline is a margin: that of its worst row. */
const isMargin = ({ value, unit, rows }: Measurement): boolean => unit === "dB" && rows.some((row) => row.margin !== undefined && row.margin === value);

/** The panel's line of the result itself. */
export function valueText(measurement: Measurement, xUnit: string, step = 0): string {
  const { value, unit } = measurement;
  if (value === undefined) {
    return measurement.reason || "—";
  }
  return sign(measurement.bound) + (isMargin(measurement) ? `${marginNumber(value)} dB` : quantity(value, unit, xUnit, step));
}

export interface RowText {
  id: string;
  label: string;
  x: string;
  value: string; // or why there is none
  limit: string;
  margin: string;
  verdict: "PASS" | "FAIL" | "";
}

/** The row whose limit judges the headline: it has no value of its own. */
const headline_row = "limit";

function rowText(measurement: Measurement, row: ResultRow, xUnit: string, step: number): RowText {
  const plain = row.unit === "Hz" || row.unit === "s";
  const margin = row.margin === undefined ? "" : (row.bound === "max" ? "≥ " : "") + (plain ? quantity(row.margin, row.unit, xUnit, step) : `${marginNumber(row.margin)} dB`);
  const isValue = row.limit === undefined && row.value !== undefined && row.value === row.margin;
  const limit = row.limit === undefined ? "" : `limit ${quantity(row.limit, row.unit, xUnit, step)}`;
  const why = row.value !== undefined && row.passed === undefined ? (row.reason ?? "") : "";
  return {
    id: row.id,
    label: row.label,
    x: row.x === undefined ? "" : quantity(row.x, row.x_unit ?? xUnit, xUnit, step),
    value: isValue ? margin : row.value !== undefined ? sign(row.bound) + quantity(row.value, row.unit, xUnit, step) : (row.reason !== measurement.reason && row.reason) || "—",
    limit: [why, limit].filter((text) => text !== "").join(", "),
    // At most this level leaves at least this margin.
    margin: isValue ? "" : margin,
    verdict: verdictOf(row.passed),
  };
}

/** A refusal of the whole result is said once, not in every row. */
export function rowTexts(measurement: Measurement | null, xUnit: string, step = 0): RowText[] {
  return (measurement?.rows ?? []).filter((row) => row.id !== headline_row).map((row) => rowText(measurement!, row, xUnit, step));
}

/** The limit and margin of the headline itself. */
export function headlineLimit(measurement: Measurement | null, xUnit: string, step = 0): RowText | null {
  const row = measurement?.rows.find((candidate) => candidate.id === headline_row);
  return row === undefined ? null : rowText(measurement!, row, xUnit, step);
}

export interface MeasurementHeadline {
  label: string;
  value: string; // "" without a result
  unit: string;
  note: string; // why there is no result, else the warnings
  verdict?: { text: string; fail: boolean };
}

/** `step` and `xUnit` of the frame, as `valueText` takes them. */
export function headlineOf(measurement: Measurement | null, step = 0, xUnit = ""): MeasurementHeadline | null {
  if (measurement === null) {
    return null;
  }
  const { value, unit } = measurement;
  const parts =
    value === undefined || isMargin(measurement) ? null : (plainParts(value, unit) ?? (unit === xUnit ? readoutParts(value, unit, step) : fixedParts(value, unit, 4)));
  const verdict = verdictOf(measurement.passed);
  return {
    label: measurement.label,
    value: value === undefined ? "" : sign(measurement.bound) + (parts?.mantissa ?? marginNumber(value)),
    unit: value === undefined ? "" : (parts?.unit ?? unit),
    note: (value === undefined && measurement.reason) || measurement.warnings.join("; "),
    ...(verdict === "" ? {} : { verdict: { text: verdict, fail: verdict === "FAIL" } }),
  };
}

/** x in the frame's x unit */
export interface MeasurementArt {
  bands: { from: number; to: number }[];
  lines: { x: number }[];
  hlines?: { y: number; dashed?: boolean }[];
  segments?: { from: number; to: number; y: number; y2?: number; dashed?: boolean; label?: string; state?: LimitState }[]; // limits; y2: the level at `to` of a sloped one
  marks: { x: number; y: number; label: string }[];
}

export function artOf(measurement: Measurement | null): MeasurementArt | null {
  if (measurement === null) {
    return null;
  }
  const { bands = [], lines = [], marks = [], levels = [], limits = [] } = measurement.art;
  return { bands, lines, marks, hlines: levels.map(({ y }) => ({ y, dashed: true })), segments: limits };
}

/** A field's unit as written; "x" is the frame's. */
export const unitOf = (field: Field, xUnit: string, levelUnit: string): string => ({ x: xUnit, hz: "Hz", s: "s", m: "m", percent: "%", db: "dB", level: levelUnit, "": "" })[field.unit ?? ""];

/** What the server took for an empty field: the value, or else the x, of the row with its id, in its unit. */
export function takenParts(field: Field, rows: ResultRow[], xUnit: string, levelUnit: string): { text: string; unit: string } | null {
  const row = rows.find((candidate) => candidate.id === field.id);
  const unit = unitOf(field, xUnit, levelUnit);
  const read = row?.unit === unit ? row.value : (row?.x_unit ?? xUnit) === unit ? row?.x : undefined;
  if (read === undefined) {
    return null;
  }
  const parts = field.unit === "level" || field.unit === "db" ? levelParts(read, unit) : fieldParts(read, unit);
  return { text: parts.mantissa, unit: parts.unit };
}

/** The rows that are points of the result's curve: those in its unit. */
export const curveRows = (measurement: Measurement): (ResultRow & { x: number; value: number })[] =>
  measurement.rows.filter((row): row is ResultRow & { x: number; value: number } => row.unit === measurement.unit && row.x !== undefined && row.value !== undefined);

/** The limits of rows with an x, joined; no extrapolation, a single one is a short level piece around it. */
export function limitCurve(rows: ResultRow[]): NonNullable<MeasurementArt["segments"]> {
  const limits = new Map<number, { limit: number; state?: LimitState }>();
  for (const { x, limit, state } of rows) {
    if (x !== undefined && limit !== undefined && limit <= (limits.get(x)?.limit ?? Infinity)) {
      limits.set(x, { limit, state });
    }
  }
  const sorted = [...limits].sort((a, b) => a[0] - b[0]);
  // A piece is as bad as the worse of its ends.
  const state = (ends: (LimitState | undefined)[]): LimitState => (ends.includes("fail") ? "fail" : ends.some((end) => end === undefined || end === null) ? null : ends.includes("close") ? "close" : "pass");
  const pieces =
    sorted.length === 1
      ? [{ from: sorted[0][0] / 1.25, to: sorted[0][0] * 1.25, y: sorted[0][1].limit, y2: sorted[0][1].limit, state: state([sorted[0][1].state]) }]
      : sorted.slice(1).map(([to, end], at) => ({ from: sorted[at][0], to, y: sorted[at][1].limit, y2: end.limit, state: state([sorted[at][1].state, end.state]) }));
  return pieces.map((piece, at) => ({ ...piece, dashed: true, ...(at === pieces.length - 1 ? { label: "Limit" } : {}) }));
}
