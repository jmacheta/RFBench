/**
 * The panel model: a schema as `device.schema` carries it becomes the sections, controls and actions the panel renders,
 * plus the text → value conversion of an edited field. Pure functions, no Svelte.
 */

import { commaQuantity, formatQuantity, parseQuantity } from "./format";

/** A JSON value as the protocol encodes a device value. */
export type JsonValue = null | boolean | number | string | JsonValue[] | { [key: string]: JsonValue };

/** One entry of a parameter's `ranges`; step 0 means continuous. */
export interface SchemaRange {
  min: number;
  max: number;
  step: number;
}

/** One option of a `choice` parameter. */
export interface SchemaChoice {
  id: string;
  label: string;
  tag_value: string;
}

/** A parameter of a schema; a field the protocol omits keeps its C++ default. */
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
  shapes_data?: boolean;
  tag?: string;
  group?: string;
  auto_of?: string;
  log_scale?: boolean;
  applies_when?: { id: string; values: string[] }; // in force only while the parameter `id` holds one of `values`
}

/** An action of a schema; the panel renders one button each and does not edit its arguments. */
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

/** A group of the panel; parent "" is top level. */
export interface SchemaGroup {
  id: string;
  label?: string;
  parent?: string;
}

/** A stream of a schema; Plot.svelte renders one plot per trace stream. */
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

/** A schema as the `device.schema` event carries it. */
export interface SchemaJson {
  device_label?: string;
  groups?: SchemaGroup[];
  parameters?: SchemaParameter[];
  actions?: SchemaAction[];
  streams?: SchemaStream[];
}

/** The control a parameter gets. */
export type ControlKind = "switch" | "number" | "select" | "text" | "table" | "readonly";

/**
 * The slider of a number parameter: over its `allowed` values when it has two or more (one position per value), else
 * over the single entry of `ranges`.
 */
export interface SliderModel {
  min: number;
  max: number;
  step: number | null; // null: the schema's step 0, continuous
  log: boolean;
  stops: number[] | null; // the allowed values in ascending order; the input holds the index
  integer: boolean; // the value is rounded to a whole number
}

/** The attributes of the slider's range input: its position domain. */
export function sliderInput(slider: SliderModel): { min: number; max: number; step: number | "any" } {
  if (slider.stops !== null) {
    return { min: 0, max: slider.stops.length - 1, step: 1 };
  }
  if (slider.log && slider.min > 0) {
    return { min: 0, max: 1, step: 0.001 };
  }
  return { min: slider.min, max: slider.max, step: slider.step ?? (slider.integer ? 1 : "any") };
}

/**
 * Maps a slider position to the value it stands for: the stop at that index, the log mapping min * (max / min) ^ pos,
 * or the position itself; an integer parameter's value is rounded.
 *
 * @param slider the slider model
 * @param pos the input's position
 *
 * @return the value to write
 */
export function sliderValue(slider: SliderModel, pos: number): number {
  let value = pos;
  if (slider.stops !== null) {
    value = slider.stops[Math.min(slider.stops.length - 1, Math.max(0, Math.round(pos)))];
  } else if (slider.log && slider.min > 0) {
    value = slider.min * Math.pow(slider.max / slider.min, pos);
  }
  return slider.integer ? Math.round(value) : value;
}

/**
 * Maps a value to the slider position that shows it: the index of the nearest stop (on a log scale for positive
 * stops), the log position clamped into 0..1, or the value itself.
 *
 * @param slider the slider model
 * @param value the parameter value
 *
 * @return the position
 */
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
  if (slider.log && slider.min > 0) {
    const pos = Math.log(value / slider.min) / Math.log(slider.max / slider.min);
    return Math.min(1, Math.max(0, pos));
  }
  return value;
}

/** One option of a select: a choice option or one of the `allowed` values. */
export interface OptionModel {
  value: number | string;
  label: string;
}

/** One parameter of the panel; `auto` is the auto switch attached to it, if it has one. */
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
  auto: ParameterModel | null;
  readOnly: boolean;
  columns: string[]; // a table's column ids
  range: string; // what the parameter permits, "" when the schema does not say
}

/** A table value as the protocol encodes it. */
export interface TableValue {
  columns: string[];
  rows: (number | string | boolean | null)[][];
}

/** Whether a unit is an SI one whose field shows the value in its shortest exact unit. */
export function siUnit(unit: string): boolean {
  return unit === "Hz" || unit === "s";
}

/** One action of the panel. */
export interface ActionModel {
  id: string;
  label: string;
  description: string;
  prompt: string;
  longRunning: boolean;
  cancellable: boolean;
  results?: SchemaParameter[];
}

/** One section of the panel: a group, its parameters and actions, and the groups nested in it by `parent`. */
export interface SectionModel {
  id: string;
  label: string;
  children: SectionModel[];
  parameters: ParameterModel[];
  actions: ActionModel[];
}

/** The whole panel: the top-level sections in schema order. */
export interface PanelModel {
  sections: SectionModel[];
}

// The parameter types the panel shows read-only: it has no editor for them.
const readonly_types = new Set(["real_array", "integer_array", "bytes"]);

/**
 * The control kind of one schema parameter: a switch for boolean, a select for choice, a number field for integer and
 * real, a text field for text, a table for table, and a read-only view for arrays, bytes and `read` access.
 *
 * @param parameter the schema parameter
 *
 * @return its control kind; an unknown type is read-only
 */
function controlKind(parameter: SchemaParameter): ControlKind {
  const type = parameter.type ?? "real";
  if (type === "table") {
    return "table"; // drawn as rows and columns, editable when the parameter is writable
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

/**
 * The 1-3-10 values inside a positive range, with its ends when they fall between them.
 *
 * @param range the single range of a log-scale parameter
 *
 * @return the stops in ascending order; empty for a range that is not positive
 */
export function decadeStops(range: { min?: number; max?: number }): number[] {
  const min = range.min ?? 0;
  const max = range.max ?? 0;
  if (!(min > 0) || !(max > min)) {
    return [];
  }
  const stops = new Set<number>([min]);
  for (let decade = Math.pow(10, Math.floor(Math.log10(min))); decade <= max; decade *= 10) {
    for (const mantissa of [1, 3]) {
      const stop = Number((mantissa * decade).toPrecision(12));
      if (stop > min && stop < max) {
        stops.add(stop);
      }
    }
  }
  stops.add(max);
  return [...stops].sort((a, b) => a - b);
}

/**
 * @return the values a writable number permits, as `100 kHz to 6 GHz` or the list of its `allowed` values; "" else
 */
export function rangeText(parameter: SchemaParameter): string {
  const unit = parameter.unit ?? "";
  if (parameter.access === "read") {
    return "";
  }
  if ((parameter.allowed ?? []).length > 1) {
    return (parameter.allowed ?? []).map((value) => commaQuantity(value, unit)).join(", ");
  }
  return (parameter.ranges ?? []).map((range) => `${commaQuantity(range.min ?? 0, unit)} to ${commaQuantity(range.max ?? 0, unit)}`).join(", ");
}

/**
 * Builds the model of one schema parameter: its kind, the slider of a single-entry range, the select options from
 * `choices` or from `allowed`, and the read-only flag of `read` access.
 *
 * @param parameter the schema parameter
 *
 * @return the parameter model
 */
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
    auto: null,
    readOnly: parameter.access === "read",
    columns: parameter.columns ?? [],
    range: rangeText(parameter),
  };
  if (kind === "number") {
    const ranges = parameter.ranges ?? [];
    const integer = parameter.type === "integer";
    const stops = [...new Set(parameter.allowed ?? [])].sort((a, b) => a - b);
    if (stops.length >= 2) {
      model.slider = { min: stops[0], max: stops[stops.length - 1], step: null, log: false, stops, integer };
    } else if (ranges.length === 1 && (parameter.log_scale ?? false) && (ranges[0].step ?? 0) <= 0 && decadeStops(ranges[0]).length >= 2) {
      // A continuous log range (an RSA's RBW) steps through 1-3-10 like an analyzer's knob; the field takes any value.
      const decades = decadeStops(ranges[0]);
      model.slider = { min: decades[0], max: decades[decades.length - 1], step: null, log: false, stops: decades, integer };
    } else if (ranges.length === 1) {
      model.slider = {
        min: ranges[0].min ?? 0,
        max: ranges[0].max ?? 0,
        step: (ranges[0].step ?? 0) > 0 ? ranges[0].step : null,
        log: parameter.log_scale ?? false,
        stops: null,
        integer,
      };
    }
    // A single allowed value becomes a select beside the field; two or more are the slider's stops. The field stays
    // typeable so the device can coerce a value outside them (the sim coerces RBW this way).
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

/**
 * Builds the model of one schema action.
 *
 * @param action the schema action
 *
 * @return the action model
 */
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

/**
 * Builds the panel model of a schema: one section per group nested by `parent`, in schema order, with the parameters
 * and actions of group "" in a top-level section; an `auto_of` parameter attaches as the auto switch of its target
 * instead of a row of its own.
 *
 * @param schema the schema as `device.schema` carries it
 *
 * @return the panel model
 */
export function buildPanel(schema: SchemaJson): PanelModel {
  const sections = new Map<string, SectionModel>();
  const top: SectionModel = { id: "", label: "", children: [], parameters: [], actions: [] };
  sections.set("", top);
  for (const group of schema.groups ?? []) {
    sections.set(group.id, {
      id: group.id,
      label: group.label === undefined || group.label === "" ? group.id : group.label,
      children: [],
      parameters: [],
      actions: [],
    });
  }
  const topLevel: SectionModel[] = [];
  for (const group of schema.groups ?? []) {
    const section = sections.get(group.id);
    if (section === undefined) {
      continue;
    }
    const parent = group.parent === undefined || group.parent === "" ? undefined : sections.get(group.parent);
    // A group whose parent is missing or itself becomes a top-level section rather than vanishing.
    if (parent !== undefined && parent.id !== section.id) {
      parent.children.push(section);
    } else {
      topLevel.push(section);
    }
  }
  for (const action of schema.actions ?? []) {
    const section = sections.get(action.group ?? "") ?? top;
    section.actions.push(actionModel(action));
  }
  const models = new Map<string, ParameterModel>();
  for (const parameter of schema.parameters ?? []) {
    models.set(parameter.id, parameterModel(parameter));
  }
  for (const parameter of schema.parameters ?? []) {
    const model = models.get(parameter.id);
    if (model === undefined) {
      continue;
    }
    const target = parameter.auto_of === undefined || parameter.auto_of === "" ? undefined : models.get(parameter.auto_of);
    if (target !== undefined) {
      target.auto = model;
      continue;
    }
    const section = sections.get(parameter.group ?? "") ?? top;
    section.parameters.push(model);
  }
  // The implicit section holds what no group names; it comes first, and only when it holds something.
  const ordered: SectionModel[] = [];
  if (top.parameters.length > 0 || top.actions.length > 0) {
    ordered.push(top);
  }
  ordered.push(...topLevel);
  return { sections: ordered };
}

/** The result of converting a field's text: the value to send, or the reason the text is no value of the parameter. */
export type TextResult = { ok: true; value: JsonValue } | { ok: false; reason: string };

/**
 * The entry of a list a value is nearest to; a tie goes to the smaller entry.
 *
 * @param allowed the list
 * @param value the value
 *
 * @return the nearest entry
 */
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

/**
 * Converts the text of an edited field to the value the protocol sends for the parameter's type. A number field takes
 * an SI prefix and an optional unit through {@link parseQuantity}.
 *
 * @param parameter the parameter whose field was edited
 * @param text the text of the field
 * @param shown the unit the field shows, see {@link parseQuantity}
 *
 * @return the JSON value, or the reason the text is no value of the type: no write, the field shows the reason
 */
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
      // A value of an `allowed` list snaps to its nearest entry; the device's own rule stays.
      const value = parameter.allowed.length >= 2 ? nearest(parameter.allowed, parsed.value) : parsed.value;
      if (parameter.type === "integer") {
        // The protocol sends an integer as a JSON integer; a fraction, even after the prefix, is invalid text.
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