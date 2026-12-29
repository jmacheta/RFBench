/** A run over several steps: the profile, `run.status`, and what the strip, the result plot and the panel show of it. */

import type { Range } from "./axis";
import { fileStamp } from "./export";
import { formatSI, levelNumber, levelText, numberText } from "./format";
import type { Field, MeasurementArt, TableRow } from "./measurement";
import { trace_modes } from "./measure";
import type { PlotPoint } from "./plot";
import type { DecodedFrame } from "./protocol";

/** A number in Hz, or channel widths not less than `at_least` Hz. */
export type Edge = number | { widths: number; at_least?: number };

export interface ProfileStep {
  id: string;
  name?: string;
  action: "power" | "sweep" | "remeasure";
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
  bandwidth?: number;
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

export interface RunStatus {
  state: "planned" | "running" | "stopping" | "stopped" | "done" | "failed"; // "planned": chosen on this page, not started
  title: string;
  profile: Profile;
  inputs: Record<string, number>;
  passed: boolean | null;
  judged: number;
  total: number;
  seconds_left: number | null;
  problem: string;
  unit: string; // of every level, "" before the first sweep
  steps: RunStep[];
  limits: { from: number; to: number; y: number; y2?: number; step: string }[];
  emissions: Emission[];
  warnings: string[];
}

/** What this page has chosen for the next start. */
export interface RunPlan {
  profile: Profile;
  inputs: Record<string, number>;
  start?: number;
  stop?: number;
  off: string[]; // ids of the steps not to measure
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

export function stepText(step: RunStep, unit: string): { text: string; tone: Tone } {
  if (step.state === "off" || step.state === "waiting") {
    return { text: step.state, tone: "wait" };
  }
  if (step.state === "failed") {
    return { text: "failed", tone: "fail" };
  }
  if (step.state === "running") {
    return { text: step.sweeps > 0 ? `sweep ${step.sweep}/${step.sweeps}` : "running", tone: "run" };
  }
  if (step.passed !== null) {
    const margin = step.margin === null ? "" : ` ${levelText(step.margin, "dB")}`;
    return { text: `${step.passed ? "PASS" : "FAIL"}${margin}`, tone: step.passed ? "pass" : "fail" };
  }
  return { text: step.value === undefined ? "measured" : levelText(step.value, unit), tone: "done" };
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
  const segments = run.limits.map((limit, at) => ({ from: limit.from, to: limit.to, y: limit.y, y2: limit.y2, ...(at === run.limits.length - 1 ? { label: "Limit" } : {}) }));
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

/** What the strip shows before a start: the plan's steps, waiting or off. */
export function plannedRun(plan: RunPlan): RunStatus {
  const edge = (value: Edge | undefined): string => (value === undefined ? "" : typeof value === "number" ? hzText(value) : `${value.widths} widths`);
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
    limits: [],
    emissions: [],
    warnings: [],
  };
}

export const action_labels = { power: "Channel power", sweep: "Sweep", remeasure: "Remeasure" };

/** The next start's steps; undefined for all. */
export function chosenSteps(plan: RunPlan): string[] | undefined {
  return plan.off.length === 0 ? undefined : plan.profile.steps.map((step) => step.id).filter((id) => !plan.off.includes(id));
}

/** `run.start`'s params; an empty input or window end is not sent. */
export const startParams = (stream: string, plan: RunPlan): Record<string, unknown> => ({
  stream,
  profile: plan.profile,
  inputs: plan.inputs,
  steps: chosenSteps(plan),
  start: plan.start,
  stop: plan.stop,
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
const froms = options([["zero", "0 Hz"], ["carrier", "Carrier"], ["band", "Band edges"]]);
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
    field("from", "Count from", "choice", "", { default: "zero", options: [{ value: "", label: "—" }, ...froms] }),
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
    field("from", "Count from", "choice", "", { default: "zero", options: froms }),
    ...edges,
    field("level", "Level", "number", "level", { optional: false }),
    field("level_stop", "Level at stop", "number", "level"),
    field("unit", "Unit", "choice", "", { default: "dBm", options: options(["dBm", "dBµV", "dBmV", "dBc"]) }),
    field("bandwidth", "Bandwidth", "number", "hz"),
    field("source", "Source", "text"),
  ],
});

const condition_ids = ["rbw", "vbw_ratio", "detector", "trace_mode", "sweeps", "sweep_time", "attenuation", "ref_level", "zero_span"];

/** `{widths, at_least}` as two columns; `at_least` stands in the column of the edge itself. */
function edgeCells(side: "start" | "stop", edge: Edge | undefined): TableRow {
  if (edge === undefined) {
    return {};
  }
  if (typeof edge === "number") {
    return { [side]: edge };
  }
  return { [`${side}_widths`]: edge.widths, ...(edge.at_least === undefined ? {} : { [side]: edge.at_least }) };
}

function cellEdge(side: "start" | "stop", row: TableRow): { [key: string]: Edge } {
  const value = row[side] as number | undefined;
  const widths = row[`${side}_widths`] as number | undefined;
  if (widths !== undefined) {
    return { [side]: { widths, ...(value === undefined ? {} : { at_least: value }) } };
  }
  return value === undefined ? {} : { [side]: value };
}

/** Without what is empty. */
const given = (entries: [string, unknown][]): Record<string, unknown> => Object.fromEntries(entries.filter(([, value]) => value !== undefined && value !== null && value !== ""));

export function stepRows(steps: ProfileStep[]): TableRow[] {
  return steps.map((step) => {
    const conditions = given(Object.entries(step.conditions ?? {}));
    if (conditions.zero_span !== undefined) {
      conditions.zero_span = conditions.zero_span === true ? "yes" : "";
    }
    return {
      ...(given([["id", step.id], ["name", step.name], ["within", step.within], ["source", step.source]]) as TableRow),
      action: step.action,
      from: step.from ?? "",
      ...edgeCells("start", step.start),
      ...edgeCells("stop", step.stop),
      ...(conditions as TableRow),
    };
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
    const conditions = given(condition_ids.map((key) => [key, key === "zero_span" ? (row[key] === "yes" ? true : undefined) : row[key]]));
    return {
      ...(given([["id", id], ["name", row.name], ["source", row.source]]) as { id: string }),
      action,
      ...(action === "remeasure" ? { within: (row.within ?? 0) as number } : { ...cellEdge("start", row), ...cellEdge("stop", row), from: String(row.from || "zero") }),
      conditions,
    };
  });
}

export function limitRows(limits: ProfileLimit[]): TableRow[] {
  return limits.map(({ start, stop, ...rest }) => ({ ...(given(Object.entries(rest)) as TableRow), ...edgeCells("start", start), ...edgeCells("stop", stop) }));
}

export function rowLimits(rows: TableRow[]): ProfileLimit[] {
  return rows.map((row) => ({
    ...(given(["from", "level", "level_stop", "unit", "bandwidth", "source"].map((key) => [key, row[key]])) as unknown as ProfileLimit),
    unit: String(row.unit ?? "dBm"),
    ...cellEdge("start", row),
    ...cellEdge("stop", row),
  }) as ProfileLimit);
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
