/** A run over several steps: the profile, `run.status`, and what the strip, the result plot and the panel show of it. */

import type { Range } from "./axis";
import { fileStamp } from "./export";
import { formatSI, levelNumber, levelText, numberText } from "./format";
import type { Field, MeasurementArt, TableRow } from "./measurement";
import { trace_modes } from "./measure";
import type { LimitState, PlotPoint } from "./plot";
import type { DecodedFrame } from "./protocol";

/** A number in Hz, channel widths not less than `at_least` Hz, or the value of an input. */
export type Edge = number | { widths: number; at_least?: number } | { input: string };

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
  step: string;
  stage: "prescan" | "final";
  harmonic: number;
}

export type Rbw = "profile" | "single"; // "single": 10 kHz where the steps allow it

/** `run.estimate`. */
export interface RunEstimate {
  steps: { id: string; sweeps: number; seconds: number | null }[];
  seconds: number | null; // the profile's way
  single: number | null; // null where no step allows 10 kHz, or while nothing is known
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
  return run.emissions.map((emission) => ({ x: emission.x, y: emission.level, final: emission.stage === "final", color: 1, shape: "diamond", fail: emission.margin < 0 }));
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
  const cell = (text: string): string => (/[",]/.test(text) ? `"${text.replaceAll('"', '""')}"` : text);
  const lines = [`# device=${line(device)}`, `# title=${line(run.title)}`, `# time=${time}`, `# unit=${run.unit}`, `# state=${run.state}`, `# verdict=${verdictText(run) || "none"}`];
  lines.push(...[...run.warnings, ...run.steps.flatMap((step) => step.warnings.map((warning) => `${step.name}: ${warning}`))].map((warning) => `# warning=${line(warning)}`));
  lines.push("step,state,verdict,margin_dB,frequency_Hz,level,limit,emission_margin_dB,stage,harmonic");
  for (const step of run.steps) {
    const head = [cell(step.name), step.state, step.passed === null ? "" : step.passed ? "PASS" : "FAIL", step.margin ?? ""];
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

export const runCsvName = (device: string, time: string): string => `${device.replace(/[^A-Za-z0-9._-]+/g, "_")}_run_${fileStamp(time)}.csv`;

export const emissionText = (emission: Emission, unit: string): { x: string; level: string; margin: string; note: string } => ({
  x: hzText(emission.x),
  level: levelNumber(emission.level, unit),
  margin: levelNumber(emission.margin, "dB"),
  note: emission.harmonic === 0 ? "" : `${numberText(emission.harmonic)}×`,
});

/** The limit line as far as the plan alone says it: absolute limits whose edges and inputs are known. */
export function plannedLimits(plan: RunPlan): RunStatus["limits"] {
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

/** What the strip shows before a start: the plan's steps, waiting or off. */
export function plannedRun(plan: RunPlan): RunStatus {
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
      name: step.name || (step.action === "sweep" ? range(edge(step.start), edge(step.stop)) : action_labels[step.action]),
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

export const action_labels = { power: "Channel power", sweep: "Sweep", remeasure: "Remeasure", obw: "Occupied bandwidth" };

/** The next start's steps; undefined for all. */
export function chosenSteps(plan: RunPlan): string[] | undefined {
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

/** `id` and, where the profile remeasures, that step too: an emission of it gets its final level. */
export function repeatSteps(run: RunStatus, id: string): string[] {
  return [id, ...run.profile.steps.filter((step) => step.action === "remeasure" && step.id !== id && run.steps.find((own) => own.id === step.id)?.state !== "off").map((step) => step.id)];
}

const field = (id: string, label: string, kind: Field["kind"], unit: Field["unit"] = "", more: Partial<Field> = {}): Field => ({ id, label, kind, unit, optional: true, ...more });

const options = (list: (string | [string, string])[]): { value: string; label: string }[] => list.map((entry) => (typeof entry === "string" ? { value: entry, label: entry.replaceAll("_", " ") } : { value: entry[0], label: entry[1] }));

const none: [string, string] = ["", "—"];
const origins = options([["zero", "0 Hz"], ["carrier", "Carrier"], ["channel", "Channel edges"], ["band", "Band edges"]]);
const edges = [
  field("start", "Start", "number", "x"),
  field("start_widths", "Start in widths", "number"),
  field("stop", "Stop", "number", "x"),
  field("stop_widths", "Stop in widths", "number"),
];

export const step_table: Field = field("steps", "Steps", "table", "", {
  min_rows: 1,
  columns: [
    field("name", "Name", "text"),
    field("action", "Action", "choice", "", { default: "sweep", options: Object.entries(action_labels).map(([value, label]) => ({ value, label })) }),
    field("from", "Count from", "choice", "", { default: "zero", options: [{ value: "", label: "—" }, ...origins] }),
    ...edges,
    field("rbw", "RBW", "number", "hz"),
    field("vbw_ratio", "VBW / RBW", "number"),
    field("detector", "Detector", "choice", "", { default: "", options: options([none, "peak", "neg_peak", "sample", "rms", "average_voltage", "quasi_peak", "cispr_average", "cispr_rms"]) }),
    field("trace_mode", "Trace", "choice", "", { default: "", options: [{ value: "", label: "—" }, ...trace_modes.filter(({ id }) => id !== "view" && id !== "blank").map(({ id, label }) => ({ value: id, label }))] }),
    field("sweeps", "Sweeps", "integer"),
    field("sweep_time", "Sweep time", "number", "s"),
    field("attenuation", "Attenuation", "number", "db"),
    field("ref_level", "Ref level", "number", "level"),
    field("zero_span", "Zero span", "choice", "", { default: "", options: options([none, ["yes", "yes"]]) }),
    field("within", "Within", "number", "db"),
    field("source", "Source", "text"),
  ],
});

export const limit_table: Field = field("limits", "Limits", "table", "", {
  min_rows: 1,
  columns: [
    field("from", "Count from", "choice", "", { default: "zero", options: origins }),
    ...edges,
    field("level", "Level", "number", "level", { optional: false }),
    field("level_stop", "Level at stop", "number", "level"),
    field("unit", "Unit", "choice", "", { default: "dBm", options: options(["dBm", "dBµV", "dBmV", "dBc"]) }),
    field("bandwidth", "Bandwidth", "number", "hz"),
    field("source", "Source", "text"),
  ],
});

const condition_ids = ["rbw", "vbw_ratio", "detector", "trace_mode", "sweeps", "sweep_time", "attenuation", "ref_level", "zero_span"];
const step_keys = ["id", "name", "action", "from", "start", "stop", "within", "source", "conditions"];
const limit_keys = ["from", "start", "stop", "level", "level_stop", "unit", "bandwidth", "source"];

/** A value that is not plain, as a cell or a name shows it. */
export function valueWords(value: unknown): string {
  const held = value as { widths?: number; at_least?: number; input?: string };
  if (held.input !== undefined) {
    return `input ${held.input}`;
  }
  if (held.widths !== undefined) {
    return `${numberText(held.widths)} × width${held.at_least === undefined ? "" : `, ≥ ${hzText(held.at_least)}`}`;
  }
  return JSON.stringify(value);
}

/** What a row does not show, or shows in words only: it goes back into the profile as it was. */
interface Kept {
  other: Record<string, unknown>;
  conditions: Record<string, unknown>;
  words: Record<string, unknown>; // by column
}

const keptOf = (row: TableRow): Kept => (row.kept === undefined ? { other: {}, conditions: {}, words: {} } : (JSON.parse(String(row.kept)) as Kept));

/** Without what is empty. */
const given = (entries: [string, unknown][]): Record<string, unknown> => Object.fromEntries(entries.filter(([, value]) => value !== undefined && value !== null && value !== ""));

const without = (object: object, keys: string[]): Record<string, unknown> => Object.fromEntries(Object.entries(object).filter(([key]) => !keys.includes(key)));

/** `{widths, at_least}` of an edge stands in two columns, `at_least` in that of the edge itself. */
function edgeCells(side: "start" | "stop", edge: Edge | undefined): Record<string, unknown> {
  if (typeof edge !== "object" || !("widths" in edge)) {
    return { [side]: edge };
  }
  return { [`${side}_widths`]: edge.widths, [side]: edge.at_least };
}

/** The cells of `flat`; a value that is no number or text is kept and shown in words. */
function toRow(flat: Record<string, unknown>, other: Record<string, unknown>, conditions: Record<string, unknown> = {}): TableRow {
  const kept: Kept = { other, conditions, words: {} };
  const cells = Object.entries(given(Object.entries(flat))).map(([key, value]) => {
    if (typeof value !== "object") {
      return [key, value as number | string];
    }
    kept.words[key] = value;
    return [key, valueWords(value)];
  });
  return { ...(Object.fromEntries(cells) as TableRow), kept: JSON.stringify(kept) };
}

/** The value of a cell; the kept one while the cell still shows its words. */
function cellValue(row: TableRow, key: string): unknown {
  const original = keptOf(row).words[key];
  return original !== undefined && row[key] === valueWords(original) ? original : row[key];
}

function cellEdge(side: "start" | "stop", row: TableRow): { [key: string]: unknown } {
  const value = cellValue(row, side);
  const widths = row[`${side}_widths`] as number | undefined;
  if (widths !== undefined) {
    return { [side]: { widths, ...(value === undefined ? {} : { at_least: value }) } };
  }
  return value === undefined ? {} : { [side]: value };
}

export function stepRows(steps: ProfileStep[]): TableRow[] {
  return steps.map((step) => {
    const conditions = given(Object.entries(step.conditions ?? {}));
    const shown = Object.fromEntries(condition_ids.map((key) => [key, conditions[key]]));
    if (typeof shown.zero_span === "boolean") {
      shown.zero_span = shown.zero_span ? "yes" : "";
    }
    return toRow(
      { id: step.id, name: step.name, action: step.action, from: step.from, within: step.within, source: step.source, ...edgeCells("start", step.start), ...edgeCells("stop", step.stop), ...shown },
      without(step, step_keys),
      without(conditions, condition_ids),
    );
  });
}

/** Ids stay where they are unique; a copied or new row gets one of its own. */
export function rowSteps(rows: TableRow[]): ProfileStep[] {
  const used = new Set<string>();
  return rows.map((row) => {
    let id = String(row.id ?? "");
    for (let number = 1; id === "" || used.has(id); ++number) {
      id = `s${number}`;
    }
    used.add(id);
    const action = (row.action ?? "sweep") as ProfileStep["action"];
    const kept = keptOf(row);
    const conditions = given(condition_ids.map((key) => [key, key === "zero_span" && row[key] === "yes" ? true : cellValue(row, key)]));
    return {
      ...kept.other,
      ...(given([["id", id], ["name", row.name], ["source", row.source], ["from", row.from]]) as { id: string }),
      action,
      ...(action === "remeasure" ? { within: (row.within ?? 0) as number } : { ...cellEdge("start", row), ...cellEdge("stop", row) }),
      conditions: { ...kept.conditions, ...conditions },
    };
  });
}

export function limitRows(limits: ProfileLimit[]): TableRow[] {
  return limits.map((limit) =>
    toRow(
      { from: limit.from, level: limit.level, level_stop: limit.level_stop, unit: limit.unit, bandwidth: limit.bandwidth, source: limit.source, ...edgeCells("start", limit.start), ...edgeCells("stop", limit.stop) },
      without(limit, limit_keys),
    ),
  );
}

export function rowLimits(rows: TableRow[]): ProfileLimit[] {
  return rows.map((row) => ({
    ...keptOf(row).other,
    ...given(["from", "level", "level_stop", "bandwidth", "source"].map((key) => [key, cellValue(row, key)])),
    unit: String(row.unit ?? "dBm"),
    ...cellEdge("start", row),
    ...cellEdge("stop", row),
  }) as unknown as ProfileLimit);
}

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

/** The server checks the rest; a string is why it is no profile. */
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
  return { id: "", standard: "", version: "", test: "Custom", ...parsed } as Profile;
}
