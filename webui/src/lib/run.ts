/** A run over several steps: the profile, `run.status`, and what the strip, the result plot and the panel show of it. */

import type { Range } from "./axis";
import { fileStamp } from "./export";
import { formatSI, levelNumber, levelText, numberText, csvCell, safePart } from "./format";
import { columnApplies, type Field, type MeasurementArt, type TableRow } from "./measurement";
import type { LimitState, PlotPoint } from "./plot";
import type { DecodedFrame } from "./protocol";

/** A number in Hz, channel widths not less than `at_least` Hz, or the value of an input. */
type Edge = number | { widths: number; at_least?: number } | { input: string };

export interface ProfileStep {
  id: string;
  name?: string;
  action: "power" | "sweep" | "remeasure" | "obw";
  start?: Edge;
  stop?: Edge;
  from?: string;
  within?: number;
  source?: string;
  conditions?: Record<string, unknown>;
}

export interface ProfileLimit {
  start: Edge;
  stop: Edge;
  from?: string;
  level: number;
  level_stop?: number;
  unit: string;
  bandwidth?: Edge;
  source?: string;
}

export interface Profile {
  id: string;
  standard: string;
  version: string;
  test: string;
  inputs: Field[];
  limits: ProfileLimit[];
  steps: ProfileStep[];
}

export interface Window {
  start: number;
  stop: number;
}

export type StepState = "off" | "waiting" | "running" | "measured" | "failed";

export interface RunStep {
  id: string;
  name: string;
  windows: Window[];
  state: StepState;
  sweep: number;
  sweeps: number;
  passed: boolean | null;
  margin: number | null;
  at: number | null;
  used: Record<string, unknown>;
  warnings: string[];
  value?: number; // of a `power` step
}

export interface Emission {
  id: number;
  x: number;
  level: number;
  limit: number;
  margin: number;
  passed: boolean;
  step: string;
  stage: "prescan" | "final";
  harmonic: number;
}

export type Rbw = "profile" | "single"; // "single": one narrow RBW where the steps allow it

/** `run.estimate`. */
export interface RunEstimate {
  steps: { id: string; sweeps: number; seconds: number | null }[];
  seconds: number | null; // the profile's way
  single: { seconds: number | null; rbw_hz: number } | null; // null where no step allows it
  suggested: Rbw;
}

export interface RunStatus {
  rbw?: Rbw;
  state: "planned" | "running" | "stopping" | "stopped" | "done" | "failed"; // "planned": chosen on this page, not started
  title: string;
  profile: Profile;
  inputs: Record<string, number | string>;
  passed: boolean | null;
  judged: number;
  total: number;
  seconds_left: number | null;
  problem: string;
  unit: string; // of every level, "" before the first sweep
  steps: RunStep[];
  limits: { from: number; to: number; y: number; y2?: number; step: string; state?: LimitState }[];
  emissions: Emission[];
  warnings: string[];
}

/** What this page has chosen for the next start. */
export interface RunPlan {
  profile: Profile;
  inputs: Record<string, number | string>;
  start?: number;
  stop?: number;
  off: string[]; // ids of the steps not to measure
  rbw?: Rbw; // unset: as suggested
}

export const underWay = (run: RunStatus): boolean => run.state === "running" || run.state === "stopping";

export function clock(seconds: number): string {
  const whole = Math.max(0, Math.round(seconds));
  return `${Math.floor(whole / 60)}:${String(whole % 60).padStart(2, "0")}`;
}

/** "" while there is none. */
export function verdictText(run: Pick<RunStatus, "passed" | "judged" | "total" | "state">): string {
  if (run.passed === null) {
    return run.state === "done" ? "no verdict" : "";
  }
  const word = run.passed ? "PASS" : "FAIL";
  return run.judged < run.total ? `${word}, ${run.judged} of ${run.total} ranges` : word;
}

/** The strip's headline: the title, then where the run is. */
export function headline(run: RunStatus): string {
  const chosen = run.steps.filter((step) => step.state !== "off");
  if (run.state === "planned") {
    return `${run.title} · ${chosen.length} step${chosen.length === 1 ? "" : "s"}`;
  }
  if (run.state === "running") {
    const at = chosen.findIndex((step) => step.state === "running");
    const where = at < 0 ? "" : ` · step ${at + 1} of ${chosen.length}`;
    const left = run.seconds_left === null ? "" : ` · ${clock(run.seconds_left)} left`;
    return `${run.title}${where}${left}`;
  }
  const word = run.state === "failed" ? `failed: ${run.problem}` : run.state === "done" ? "done" : run.state;
  const verdict = verdictText(run);
  return [run.title, word, run.state === "failed" ? "" : verdict].filter((part) => part !== "").join(" · ");
}

export type Tone = "pass" | "fail" | "run" | "wait" | "done";

export function stepText(run: RunStatus, step: RunStep): { text: string; tone: Tone } {
  if (step.state === "off" || step.state === "waiting") {
    return { text: step.state, tone: "wait" };
  }
  if (step.state === "failed") {
    return { text: "failed", tone: "fail" };
  }
  if (step.state === "running") {
    return { text: step.sweeps > 0 ? `sweep ${step.sweep}/${step.sweeps}` : "running", tone: "run" };
  }
  // An occupied bandwidth says its width, not a margin.
  const obw = run.profile.steps.find((own) => own.id === step.id)?.action === "obw";
  const value = step.value === undefined ? "" : obw ? hzText(step.value) : levelText(step.value, run.unit);
  if (step.passed !== null) {
    const said = obw ? value : step.margin === null ? "" : levelText(step.margin, "dB");
    return { text: [step.passed ? "PASS" : "FAIL", said].filter((part) => part !== "").join(" "), tone: step.passed ? "pass" : "fail" };
  }
  return { text: value || "measured", tone: "done" };
}

export const stepProgress = (step: RunStep): number => (step.state === "running" && step.sweeps > 0 ? step.sweep / step.sweeps : 0);

/** A frequency as short as it is exact, to 6 digits. */
export function hzText(value: number): string {
  const parts = formatSI(value, "Hz");
  return `${parts.mantissa} ${parts.unit}`;
}

/** From the lowest window of the step to its highest; null without one. */
export function stepSpan(step: RunStep): Window | null {
  return step.windows.length === 0 ? null : { start: Math.min(...step.windows.map((window) => window.start)), stop: Math.max(...step.windows.map((window) => window.stop)) };
}

/** What the result's frequency axis always holds: every limit and every chosen window. */
export function runSpan(run: RunStatus): [number, number] | null {
  const ends = [
    ...run.limits.flatMap((limit) => [limit.from, limit.to]),
    ...run.steps.filter((step) => step.state !== "off").flatMap((step) => step.windows.flatMap((window) => [window.start, window.stop])),
  ];
  return ends.length === 0 ? null : [Math.min(...ends), Math.max(...ends)];
}

/** The limit line, and the running step's windows tinted. */
export function runArt(run: RunStatus): MeasurementArt {
  const segments = run.limits.map((limit, at) => ({ from: limit.from, to: limit.to, y: limit.y, y2: limit.y2, state: limit.state, ...(at === run.limits.length - 1 ? { label: "Limit" } : {}) }));
  const bands = run.steps.filter((step) => step.state === "running").flatMap((step) => step.windows.map((window) => ({ from: window.start, to: window.stop })));
  return { bands, lines: [], marks: [], segments };
}

export function runPoints(run: RunStatus): PlotPoint[] {
  return run.emissions.map((emission) => ({ x: emission.x, y: emission.level, final: emission.stage === "final", color: 1, shape: "diamond", fail: !emission.passed }));
}

/** The result's frame with the ends of the run's span, so the axis is whole from the start; `frame` null before the first. */
export function resultFrame(frame: DecodedFrame | null, run: RunStatus, device: string, stream: string, channel: string): DecodedFrame | null {
  const span = runSpan(run);
  if (span === null) {
    return frame;
  }
  const xs = frame?.header.x.points ?? [];
  const before = xs.length === 0 || xs[0] > span[0] ? [span[0]] : [];
  const after = xs.length === 0 || xs[xs.length - 1] < span[1] ? [span[1]] : [];
  if (frame !== null && before.length === 0 && after.length === 0) {
    return frame;
  }
  const points = [...before, ...xs, ...after];
  const pad = (values: Float32Array | undefined): Float32Array => {
    const padded = new Float32Array(points.length).fill(NaN);
    padded.set(values ?? [], before.length);
    return padded;
  };
  const header = frame?.header ?? {
    device, stream, sequence: 0, settings_sequence: 0, time_start: "", time: "", device_sweep_count: null, x: { unit: "Hz" }, y: null,
    channels: [{ id: channel, unit: run.unit || "dBm", complex: false }], provenance: {}, info: {}, complete: false, gap: false, uncalibrated: false, overload: false,
  };
  const channels = frame?.channels ?? header.channels.map((channel) => ({ ...channel, values: undefined }));
  return {
    header: { ...header, x: { unit: header.x.unit ?? "Hz", points, count: points.length } },
    channels: channels.map((channel) => ({ ...channel, values: pad(channel.values) })),
  };
}

const headroom = 10; // dB above and below what is shown

/** Grows as the run finds more and never shrinks, so the level axis holds. */
export function resultRange(held: Range | null, run: RunStatus, values: Iterable<number>): Range | null {
  let min = held === null ? Infinity : held.min + headroom;
  let max = held === null ? -Infinity : held.max - headroom;
  const take = (value: number): void => {
    if (Number.isFinite(value)) {
      min = Math.min(min, value);
      max = Math.max(max, value);
    }
  };
  for (const value of values) {
    take(value);
  }
  for (const limit of run.limits) {
    take(limit.y);
    take(limit.y2 ?? limit.y);
  }
  return min > max ? null : { min: Math.floor(min / 10) * 10 - headroom, max: Math.ceil(max / 10) * 10 + headroom };
}

/** One row per emission with its step, and one for a step without any. */
export function runCsv(run: RunStatus, device: string, time: string): string {
  const line = (text: string): string => text.replace(/[\r\n]+/g, " ");
  const lines = [`# device=${line(device)}`, `# title=${line(run.title)}`, `# time=${time}`, `# unit=${run.unit}`, `# state=${run.state}`, `# verdict=${verdictText(run) || "none"}`];
  lines.push(...[...run.warnings, ...run.steps.flatMap((step) => step.warnings.map((warning) => `${step.name}: ${warning}`))].map((warning) => `# warning=${line(warning)}`));
  lines.push("step,state,verdict,margin_dB,frequency_Hz,level,limit,emission_margin_dB,stage,harmonic");
  for (const step of run.steps) {
    const head = [csvCell(step.name), step.state, step.passed === null ? "" : step.passed ? "PASS" : "FAIL", step.margin ?? ""];
    const own = run.emissions.filter((emission) => emission.step === step.id);
    for (const emission of own) {
      lines.push([...head, emission.x, emission.level, emission.limit, emission.margin, emission.stage, emission.harmonic || ""].join(","));
    }
    if (own.length === 0) {
      lines.push([...head, "", "", "", "", "", ""].join(","));
    }
  }
  return `${lines.join("\n")}\n`;
}

export const runCsvName = (device: string, time: string): string => `${safePart(device)}_run_${fileStamp(time)}.csv`;

export const emissionText = (emission: Emission, unit: string): { x: string; level: string; margin: string; note: string } => ({
  x: hzText(emission.x),
  level: levelNumber(emission.level, unit),
  margin: levelNumber(emission.margin, "dB"),
  note: emission.harmonic === 0 ? "" : `${numberText(emission.harmonic)}×`,
});

/** The limit line as far as the plan alone says it: absolute limits whose edges and inputs are known. */
function plannedLimits(plan: RunPlan): RunStatus["limits"] {
  const inputs: Record<string, unknown> = { ...Object.fromEntries(plan.profile.inputs.map((field) => [field.id, field.default])), ...plan.inputs };
  const number = (value: unknown): number => (typeof value === "number" ? value : NaN);
  const edge = (value: Edge): number =>
    typeof value === "number" ? value : "input" in value ? number(inputs[value.input]) : Math.max(value.widths * number(inputs.width), value.at_least ?? 0);
  return plan.profile.limits.flatMap((limit) => {
    if (limit.unit === "dBc") {
      return [];
    }
    const [from, to, level, last] = [edge(limit.start), edge(limit.stop), limit.level, limit.level_stop ?? limit.level];
    const [low, high] = limit.from === "carrier" ? [number(inputs.carrier), number(inputs.carrier)] : limit.from === "band" ? [number(inputs.band_start), number(inputs.band_stop)] : [0, 0];
    const above = { from: high + from, to: high + to, y: level, y2: last };
    // `carrier` and `band` count both ways, mirrored
    const pieces = limit.from === "carrier" || limit.from === "band" ? [{ from: low - to, to: low - from, y: last, y2: level }, above] : [above];
    return pieces.flatMap((piece) => {
      const start = Math.max(piece.from, plan.start ?? 0);
      const stop = Math.min(piece.to, plan.stop ?? Infinity);
      const at = (x: number): number => piece.y + ((piece.y2 - piece.y) * (x - piece.from)) / (piece.to - piece.from);
      return stop > start ? [{ from: start, to: stop, y: at(start), y2: at(stop), step: "", state: null }] : [];
    });
  });
}

/** What the strip shows before a start: the plan's steps, waiting or off; `table` is the form of a step. */
export function plannedRun(plan: RunPlan, table?: Field): RunStatus {
  const action = (value: string): string => table?.columns?.find((column) => column.id === "action")?.options?.find((option) => option.value === value)?.label ?? value;
  const edge = (value: Edge | undefined): string => (value === undefined ? "" : typeof value === "number" ? hzText(value) : valueWords(value));
  /** "88–108 MHz": a unit both ends share is said once. */
  const range = (from: string, to: string): string => {
    const [number, unit] = from.split(" ");
    return `${to.endsWith(` ${unit}`) ? number : from}–${to}`;
  };
  return {
    state: "planned",
    title: plan.profile.standard === "" ? plan.profile.test : `${plan.profile.standard} ${plan.profile.version} ${plan.profile.test}`,
    profile: plan.profile,
    inputs: plan.inputs,
    passed: null,
    judged: 0,
    total: 0,
    seconds_left: null,
    problem: "",
    unit: "",
    steps: plan.profile.steps.map((step) => ({
      id: step.id,
      name: step.name || (step.action === "sweep" ? range(edge(step.start), edge(step.stop)) : action(step.action)),
      windows: [],
      state: plan.off.includes(step.id) ? "off" : "waiting",
      sweep: 0,
      sweeps: 0,
      passed: null,
      margin: null,
      at: null,
      used: {},
      warnings: [],
    })),
    limits: plannedLimits(plan),
    emissions: [],
    warnings: [],
  };
}

/** The next start's steps; undefined for all. */
function chosenSteps(plan: RunPlan): string[] | undefined {
  return plan.off.length === 0 ? undefined : plan.profile.steps.map((step) => step.id).filter((id) => !plan.off.includes(id));
}

export const rbwOf = (plan: RunPlan, estimate: RunEstimate | null): Rbw => plan.rbw ?? estimate?.suggested ?? "profile";

export function durationText(seconds: number | null | undefined): string {
  if (seconds === null || seconds === undefined) {
    return "";
  }
  if (seconds < 59.5) {
    return `≈ ${Math.max(1, Math.round(seconds))} s`;
  }
  const minutes = Math.round(seconds / 60);
  return minutes < 60 ? `≈ ${minutes} min` : `≈ ${Math.floor(minutes / 60)} h ${minutes % 60} min`;
}

/** `run.start`'s params; an empty input or window end is not sent. */
export const startParams = (stream: string, plan: RunPlan): Record<string, unknown> => ({
  stream,
  profile: plan.profile,
  inputs: plan.inputs,
  steps: chosenSteps(plan),
  start: plan.start,
  stop: plan.stop,
  rbw: plan.rbw,
});

/** What Continue measures: the chosen steps without a result; undefined: the server knows which. */
export function continueSteps(run: RunStatus, off: string[]): string[] | undefined {
  return off.length === 0 ? undefined : run.steps.filter((step) => step.state !== "measured" && step.state !== "off" && !off.includes(step.id)).map((step) => step.id);
}

/** The steps still to measure, chosen in this page or not. */
export function remainingSteps(run: RunStatus, off: string[]): string[] {
  return continueSteps(run, off) ?? run.steps.filter((step) => step.state !== "measured" && step.state !== "off").map((step) => step.id);
}

/** `id` and, where the profile remeasures, that step too: an emission of it gets its final level. */
export function repeatSteps(run: RunStatus, id: string): string[] {
  return [id, ...run.profile.steps.filter((step) => step.action === "remeasure" && step.id !== id && run.steps.find((own) => own.id === step.id)?.state !== "off").map((step) => step.id)];
}

/** The server's form of a profile, of `run.profiles`. A column's id is the path of its key. */
export interface RunFields {
  steps: Field;
  limits: Field;
}

/** A value that is not plain, as a cell or a name shows it. */
function valueWords(value: unknown): string {
  const held = value as { widths?: number; at_least?: number; input?: string };
  if (held.input !== undefined) {
    return `input ${held.input}`;
  }
  if (held.widths !== undefined) {
    return `${numberText(held.widths)} × width${held.at_least === undefined ? "" : `, ≥ ${hzText(held.at_least)}`}`;
  }
  return JSON.stringify(value);
}

/** What a row does not show in a column: a step's id and, by column, what is only said in words. */
interface Kept {
  id?: string;
  words: Record<string, unknown>;
}

const keptOf = (row: TableRow): Kept => (row.kept === undefined ? { words: {} } : (JSON.parse(String(row.kept)) as Kept));

const at = (source: unknown, path: string): unknown => path.split(".").reduce<unknown>((held, key) => (held as Record<string, unknown> | undefined)?.[key], source);

function put(target: Record<string, unknown>, path: string, value: unknown): void {
  const keys = path.split(".");
  let held = target;
  for (const key of keys.slice(0, -1)) {
    held = (held[key] ??= {}) as Record<string, unknown>;
  }
  held[keys[keys.length - 1]] = value;
}

/** Of a column "x.widths" beside a column "x": "x", which then is a number, or `{widths, at_least}` with the number as `at_least`. */
const edgeOf = (columns: Field[], id: string): string | undefined => {
  const base = id.replace(/\.widths$/, "");
  return base !== id && columns.some((column) => column.id === base) ? base : undefined;
};

const hasWidths = (columns: Field[], id: string): boolean => columns.some((column) => column.id === `${id}.widths`);

function toRow(table: Field, source: unknown, id?: string): TableRow {
  const columns = table.columns ?? [];
  const kept: Kept = { id, words: {} };
  const row: TableRow = {};
  for (const column of columns) {
    const base = edgeOf(columns, column.id);
    let value = at(source, base ?? column.id);
    const widths = typeof value === "object" && value !== null && "widths" in value;
    if (base !== undefined) {
      value = widths ? (value as { widths: number }).widths : undefined;
    } else if (widths && hasWidths(columns, column.id)) {
      value = (value as { at_least?: number }).at_least;
    }
    if (value === undefined || value === null || value === "" || value === false) {
      continue;
    }
    if (typeof value === "object") {
      kept.words[column.id] = value;
      row[column.id] = valueWords(value);
    } else {
      row[column.id] = value === true ? "true" : (value as number | string);
    }
  }
  return kept.id === undefined && Object.keys(kept.words).length === 0 ? row : { ...row, kept: JSON.stringify(kept) };
}

/** The value of a cell; the kept one while the cell still shows its words. */
function cellValue(row: TableRow, key: string): unknown {
  const original = keptOf(row).words[key];
  return original !== undefined && row[key] === valueWords(original) ? original : row[key];
}

function fromRow(table: Field, row: TableRow): Record<string, unknown> {
  const columns = table.columns ?? [];
  const out: Record<string, unknown> = {};
  for (const column of columns) {
    if (edgeOf(columns, column.id) !== undefined || !columnApplies(table, row, column)) {
      continue;
    }
    let value = cellValue(row, column.id) ?? (column.kind === "choice" && !column.optional ? column.default : undefined);
    if (column.kind === "choice" && value === "true") {
      value = true;
    }
    const widths = hasWidths(columns, column.id) ? row[`${column.id}.widths`] : undefined;
    if (widths !== undefined && widths !== "") {
      value = { widths, ...(value === undefined || value === "" ? {} : { at_least: value }) };
    }
    if (value !== undefined && value !== "") {
      put(out, column.id, value);
    }
  }
  return out;
}

export const stepRows = (steps: ProfileStep[], table: Field): TableRow[] => steps.map((step) => toRow(table, step, step.id));

/** Ids stay where they are unique; a copied or new row gets one of its own. */
export function rowSteps(rows: TableRow[], table: Field): ProfileStep[] {
  const used = new Set<string>();
  return rows.map((row) => {
    let id = keptOf(row).id ?? "";
    for (let number = 1; id === "" || used.has(id); ++number) {
      id = `s${number}`;
    }
    used.add(id);
    return { id, ...fromRow(table, row) } as ProfileStep;
  });
}

export const limitRows = (limits: ProfileLimit[], table: Field): TableRow[] => limits.map((limit) => toRow(table, limit));

export const rowLimits = (rows: TableRow[], table: Field): ProfileLimit[] => rows.map((row) => fromRow(table, row) as unknown as ProfileLimit);

const input = (id: string, label: string): Field => ({ id, label, kind: "number", unit: "hz", optional: true });

/** A sweep over the window on screen with one level limit: a start to edit. */
export function customProfile(span: Window): Profile {
  return {
    id: "",
    standard: "",
    version: "",
    test: "Custom",
    inputs: [input("carrier", "Carrier"), input("width", "Channel width"), input("band_start", "Band start"), input("band_stop", "Band stop")],
    limits: [{ start: span.start, stop: span.stop, from: "zero", level: -36, unit: "dBm" }],
    steps: [{ id: "s1", action: "sweep", start: span.start, stop: span.stop, from: "zero", conditions: { detector: "peak", trace_mode: "max_hold", sweeps: 10 } }],
  };
}

/** The profiles of a standard's version, the newest version without one; of those the test by name, else the first. */
export function pickProfile(profiles: Profile[], standard: string, version?: string, test?: string): Profile | undefined {
  const own = profiles.filter((profile) => profile.standard === standard);
  const tests = own.filter((profile) => profile.version === (version ?? own[0]?.version));
  return tests.find((profile) => profile.test === test) ?? tests[0];
}

/** The next start with another profile: what was typed stays where the new one asks for it, all steps are on. */
export function withProfile(plan: RunPlan | null, profile: Profile): RunPlan {
  const asked = new Set(profile.inputs.map((field) => field.id));
  return { profile, inputs: Object.fromEntries(Object.entries(plan?.inputs ?? {}).filter(([id]) => asked.has(id))), start: plan?.start, stop: plan?.stop, off: [], rbw: plan?.rbw };
}

/** To edit: it is no standard's any more; the sources stay. */
export const customCopy = (profile: Profile): Profile => ({ ...profile, id: "", standard: "", version: "", test: "Custom" });

export const profileText = (profile: Profile): string => `${JSON.stringify(profile, null, 2)}\n`;

/** A file is never a standard's. The server checks the rest; a string is why it is no profile. */
export function parseProfile(text: string): Profile | string {
  let parsed: Partial<Profile>;
  try {
    parsed = JSON.parse(text) as Partial<Profile>;
  } catch {
    return "the file is not JSON";
  }
  const lists = [parsed?.inputs, parsed?.limits, parsed?.steps];
  if (!lists.every((list) => Array.isArray(list) && list.every((entry) => typeof entry === "object" && entry !== null))) {
    return "the file is not a profile: it needs inputs, limits and steps";
  }
  return customCopy(parsed as Profile);
}
