import { formatQuantity, parseQuantity } from "./format";

export type JsonValue = null | boolean | number | string | JsonValue[] | { [key: string]: JsonValue };

/** step 0 means continuous */
interface SchemaRange {
  min: number;
  max: number;
  step: number;
}

export interface SchemaChoice {
  id: string;
  label: string;
  tag_value: string;
}

/** A field the protocol omits keeps its C++ default. */
export interface SchemaParameter {
  id: string;
  label?: string;
  description?: string;
  type?: string;
  access?: string;
  unit?: string;
  ranges?: SchemaRange[];
  allowed?: number[];
  choices?: SchemaChoice[];
  columns?: string[];
  column_labels?: string[]; // unset: by their ids
  column_units?: string[];
  column_choices?: SchemaChoice[][]; // empty for a column of numbers
  may_be_empty?: boolean; // the device takes the table without rows
  shapes_data?: boolean;
  tag?: string;
  group?: string;
  auto_of?: string;
  log_scale?: boolean;
  applies_when?: { id: string; values: string[] }; // in force only while the parameter `id` holds one of `values`
  advanced?: boolean; // an expert setting, drawn under "More"
  default_value?: JsonValue; // what a preset sets
}

export interface SchemaAction {
  id: string;
  label?: string;
  description?: string;
  arguments?: SchemaParameter[];
  results?: SchemaParameter[];
  prompt?: string;
  long_running?: boolean;
  cancellable?: boolean;
  tag?: string;
  group?: string;
}

/** parent "" is top level */
interface SchemaGroup {
  id: string;
  label?: string;
  parent?: string;
}

/** A channel list that is empty has nothing to draw; the frames may be two-dimensional. */
export const isTraceStream = (stream: SchemaStream): boolean => (stream.kind ?? "trace") === "trace" && (stream.channels?.length ?? 1) > 0;

export interface SchemaStream {
  id: string;
  label?: string;
  kind?: string;
  channels?: string[];
  channel_labels?: string[]; // what each channel is called, in channel order; unset: by its id
  group?: string;
  source?: string; // set on a stream the server computes from the `iq` stream of this id
  y_unit?: string; // two-dimensional frames: the unit of their y axis, "s" when the rows are time
}

/** `jobs` of `device.schema`: the server decides what the device can do; a job it cannot is absent. */
export interface Jobs {
  autoset?: true;
  preset?: true;
  /** A level calibration puts at most `limit_dbm` into the input, and `margin_db` below what the input stands. */
  level?: { limit_dbm: number; margin_db: number };
  response?: true;
  generator?: true;
  record?: true;
  vna?: { ports: number };
  ecal?: { ports: number };
  /** The streams a measurement run takes. */
  run?: string[];
}

export interface SchemaJson {
  device_label?: string;
  groups?: SchemaGroup[];
  parameters?: SchemaParameter[];
  actions?: SchemaAction[];
  streams?: SchemaStream[];
}

type ControlKind = "switch" | "number" | "select" | "text" | "table" | "readonly";

/** Over the `allowed` values when it has two or more, else over the single entry of `ranges`. */
export interface SliderModel {
  min: number;
  max: number;
  step: number | null; // null: the schema's step 0, continuous
  stops: number[] | null; // the allowed values in ascending order; the input holds the index
  integer: boolean; // the value is rounded to a whole number
}

export function sliderInput(slider: SliderModel): { min: number; max: number; step: number | "any" } {
  if (slider.stops !== null) {
    return { min: 0, max: slider.stops.length - 1, step: 1 };
  }
  return { min: slider.min, max: slider.max, step: slider.step ?? (slider.integer ? 1 : "any") };
}

/** The stop at that index or the position itself. */
export function sliderValue(slider: SliderModel, pos: number): number {
  let value = pos;
  if (slider.stops !== null) {
    value = slider.stops[Math.min(slider.stops.length - 1, Math.max(0, Math.round(pos)))];
 
  }
  return slider.integer ? Math.round(value) : value;
}

/** The nearest stop, on a log scale for positive stops. */
export function sliderPosition(slider: SliderModel, value: number): number {
  if (slider.stops !== null) {
    const distance = (stop: number): number =>
      stop > 0 && value > 0 ? Math.abs(Math.log(stop / value)) : Math.abs(stop - value);
    let best = 0;
    slider.stops.forEach((stop, index) => {
      if (distance(stop) < distance(slider.stops![best])) {
        best = index;
      }
    });
    return best;
  }
  return value;
}

interface OptionModel {
  value: number | string;
  label: string;
}

/** `auto` is the auto switch attached to it. */
export interface ParameterModel {
  id: string;
  label: string;
  description: string;
  unit: string;
  type: string;
  kind: ControlKind;
  slider: SliderModel | null;
  options: OptionModel[];
  allowed: number[]; // the parameter's own `allowed` list; a committed value snaps to its nearest entry
  ranges: SchemaRange[];
  auto: ParameterModel | null;
  readOnly: boolean;
  columns: string[];
  columnLabels: string[];
  columnUnits: string[];
  columnChoices: SchemaChoice[][];
  mayBeEmpty: boolean;
  range: string; // what the parameter permits, "" when the schema does not say
}

export interface TableValue {
  columns: string[];
  rows: (number | string | boolean | null)[][];
}

export function siUnit(unit: string): boolean {
  return unit === "Hz" || unit === "s";
}

export interface ActionModel {
  id: string;
  label: string;
  description: string;
  prompt: string;
  longRunning: boolean;
  cancellable: boolean;
  results?: SchemaParameter[];
}

const readonly_types = new Set(["real_array", "integer_array", "bytes"]);
const slider_units = new Set(["dB", "dBm", "dBFS"]);

/** Arrays, bytes and `read` access are read-only. */
function controlKind(parameter: SchemaParameter): ControlKind {
  const type = parameter.type ?? "real";
  if (type === "table") {
    return "table";
  }
  if (parameter.access === "read" || readonly_types.has(type)) {
    return "readonly";
  }
  if (type === "boolean") {
    return "switch";
  }
  if (type === "choice") {
    return "select";
  }
  if (type === "text") {
    return "text";
  }
  if (type === "integer" || type === "real") {
    return "number";
  }
  return "readonly";
}

/** `100 kHz to 6 GHz` or the list of its `allowed` values; "" else. */
export function rangeText(parameter: SchemaParameter): string {
  const unit = parameter.unit ?? "";
  if (parameter.access === "read") {
    return "";
  }
  if ((parameter.allowed ?? []).length > 1) {
    return (parameter.allowed ?? []).map((value) => formatQuantity(value, unit)).join(", ");
  }
  return (parameter.ranges ?? []).map((range) => `${formatQuantity(range.min ?? 0, unit)} to ${formatQuantity(range.max ?? 0, unit)}`).join(", ");
}

function parameterModel(parameter: SchemaParameter): ParameterModel {
  const kind = controlKind(parameter);
  const model: ParameterModel = {
    id: parameter.id,
    label: parameter.label === undefined || parameter.label === "" ? parameter.id : parameter.label,
    description: parameter.description ?? "",
    unit: parameter.unit ?? "",
    type: parameter.type ?? "real",
    kind,
    slider: null,
    options: [],
    allowed: [...(parameter.allowed ?? [])],
    ranges: parameter.ranges ?? [],
    auto: null,
    readOnly: parameter.access === "read",
    columns: parameter.columns ?? [],
    columnLabels: parameter.column_labels ?? [],
    columnUnits: parameter.column_units ?? [],
    columnChoices: parameter.column_choices ?? [],
    mayBeEmpty: parameter.may_be_empty === true,
    range: rangeText(parameter),
  };
  if (kind === "number") {
    const ranges = parameter.ranges ?? [];
    const integer = parameter.type === "integer";
    const stops = [...new Set(parameter.allowed ?? [])].sort((a, b) => a - b);
    // A slider only where dragging sets a level by feel: a writable setting in dB.
    const sliding = !model.readOnly && slider_units.has(model.unit) && parameter.tag !== "spectrum.display_range";
    if (sliding && stops.length >= 2) {
      model.slider = { min: stops[0], max: stops[stops.length - 1], step: null, stops, integer };
    } else if (sliding && ranges.length === 1) {
      model.slider = {
        min: ranges[0].min ?? 0,
        max: ranges[0].max ?? 0,
        step: (ranges[0].step ?? 0) > 0 ? ranges[0].step : null,
        stops: null,
        integer,
      };
    }
    // The field stays typeable so the device can coerce a value outside the stops.
    if (stops.length === 1) {
      model.options.push({ value: stops[0], label: formatQuantity(stops[0], parameter.unit ?? "") });
    }
  } else if (kind === "select") {
    for (const choice of parameter.choices ?? []) {
      model.options.push({ value: choice.id, label: choice.label === "" ? choice.id : choice.label });
    }
  }
  return model;
}

export function actionModel(action: SchemaAction): ActionModel {
  return {
    id: action.id,
    label: action.label === undefined || action.label === "" ? action.id : action.label,
    description: action.description ?? "",
    prompt: action.prompt ?? "",
    longRunning: action.long_running ?? false,
    cancellable: action.cancellable ?? false,
    results: action.results ?? [],
  };
}

/** An `auto_of` parameter is drawn by its target and only reached through it. */
export function panelModels(schema: SchemaJson): { parameters: Map<string, ParameterModel>; actions: Map<string, ActionModel> } {
  const parameters = new Map((schema.parameters ?? []).map((parameter) => [parameter.id, parameterModel(parameter)]));
  for (const parameter of schema.parameters ?? []) {
    const target = parameters.get(parameter.auto_of ?? "");
    if (target !== undefined) {
      target.auto = parameters.get(parameter.id) ?? null;
      parameters.delete(parameter.id);
    }
  }
  return { parameters, actions: new Map((schema.actions ?? []).map((action) => [action.id, actionModel(action)])) };
}

export type TextResult = { ok: true; value: JsonValue } | { ok: false; reason: string };

function nearest(allowed: number[], value: number): number {
  let best = allowed[0];
  for (const entry of allowed) {
    const distance = Math.abs(entry - value);
    // A tie goes to the smaller entry whatever the list's order.
    if (distance < Math.abs(best - value) || (distance === Math.abs(best - value) && entry < best)) {
      best = entry;
    }
  }
  return best;
}

export function convertText(parameter: ParameterModel, text: string, shown?: string): TextResult {
  const trimmed = text.trim();
  switch (parameter.kind) {
    case "switch":
      if (trimmed === "true") {
        return { ok: true, value: true };
      }
      return trimmed === "false" ? { ok: true, value: false } : { ok: false, reason: "not true or false" };
    case "number": {
      const parsed = parseQuantity(trimmed, parameter.unit, shown);
      if (!parsed.ok) {
        return parsed;
      }
      // The device's own rule stays.
      const value = parameter.allowed.length >= 2 ? nearest(parameter.allowed, parsed.value) : parsed.value;
      if (parameter.type === "integer") {
        // The protocol sends an integer as a JSON integer.
        return Number.isSafeInteger(value) ? { ok: true, value } : { ok: false, reason: "not a whole number" };
      }
      return { ok: true, value };
    }
    case "select":
    case "text":
      return trimmed === "" ? { ok: false, reason: "empty" } : { ok: true, value: trimmed };
    case "table":
    case "readonly":
      return { ok: false, reason: "read-only" };
  }
}